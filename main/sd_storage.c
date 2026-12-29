#include "sd_storage.h"
#include "board_pins.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

static const char *TAG = "SD_STORAGE";

static sdmmc_card_t *s_sd_card = NULL;
static bool s_spi_initialized = false;

esp_err_t sd_storage_ensure_dir(const char *path)
{
    if (!path) return ESP_ERR_INVALID_ARG;
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    }
    if (mkdir(path, 0777) == 0 || errno == EEXIST) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "mkdir(%s) failed: %s", path, strerror(errno));
    return ESP_FAIL;
}

esp_err_t sd_storage_init(void)
{
    if (s_sd_card != NULL) return ESP_OK;

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = SDSPI_MOSI_GPIO,
        .miso_io_num = SDSPI_MISO_GPIO,
        .sclk_io_num = SDSPI_CLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };

    esp_err_t ret = spi_bus_initialize(SDSPI_HOST_ID, &bus_cfg, SDSPI_DEFAULT_DMA);
    if (ret == ESP_OK) {
        s_spi_initialized = true;
    } else if (ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "SPI3 init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SDSPI_HOST_ID;

    sdspi_device_config_t dev_cfg = SDSPI_DEVICE_CONFIG_DEFAULT();
    dev_cfg.gpio_cs = SDSPI_CS_DAT3_GPIO;
    dev_cfg.host_id = SDSPI_HOST_ID;

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };

    ret = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host, &dev_cfg, &mount_cfg, &s_sd_card);
    if (ret != ESP_OK) {
        s_sd_card = NULL;
        ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "SD card mounted at %s", SD_MOUNT_POINT);
    sd_storage_ensure_dir(SD_NOTES_DIR);
    sd_storage_ensure_dir(SD_SYNC_DIR);
    sd_storage_ensure_dir(SD_HISTORY_DIR);
    sd_storage_ensure_dir(SD_META_DIR);
    return ESP_OK;
}

void sd_storage_deinit(void)
{
    if (s_sd_card != NULL) {
        esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_sd_card);
        s_sd_card = NULL;
    }
    if (s_spi_initialized) {
        spi_bus_free(SDSPI_HOST_ID);
        s_spi_initialized = false;
    }
    ESP_LOGI(TAG, "SD card unmounted and SPI3 freed.");
}

bool sd_storage_is_mounted(void)
{
    return s_sd_card != NULL;
}

static bool has_ext(const char *name, const char *ext)
{
    size_t nlen = strlen(name);
    size_t elen = strlen(ext);
    return (nlen > elen) && (strcasecmp(name + nlen - elen, ext) == 0);
}

static int compare_entries(const void *a, const void *b)
{
    const sd_file_entry_t *ea = (const sd_file_entry_t *)a;
    const sd_file_entry_t *eb = (const sd_file_entry_t *)b;
    if (ea->is_dir != eb->is_dir) {
        return ea->is_dir ? -1 : 1;
    }
    return strcasecmp(ea->name, eb->name);
}

esp_err_t sd_storage_list_notes(const char *dir_path,
                                sd_file_entry_t *out_entries,
                                size_t max_entries,
                                size_t *out_count)
{
    if (!dir_path || !out_entries || !out_count) return ESP_ERR_INVALID_ARG;
    *out_count = 0;
    if (!s_sd_card) return ESP_ERR_INVALID_STATE;

    DIR *dir = opendir(dir_path);
    if (!dir) return ESP_FAIL;

    size_t count = 0;
    struct dirent *ent;
    char full[384];
    while ((ent = readdir(dir)) != NULL && count < max_entries) {
        if (ent->d_name[0] == '.') continue; // Hide dotfiles / .sync / .history

        snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;

        bool is_dir = S_ISDIR(st.st_mode);
        bool is_md = !is_dir && has_ext(ent->d_name, ".md");
        bool is_txt = !is_dir && has_ext(ent->d_name, ".txt");
        if (!is_dir && !is_md && !is_txt) continue;

        sd_file_entry_t *dst = &out_entries[count++];
        memset(dst, 0, sizeof(*dst));
        strncpy(dst->name, ent->d_name, sizeof(dst->name) - 1);
        dst->size = is_dir ? 0 : (size_t)st.st_size;
        dst->mtime = st.st_mtime;
        dst->is_dir = is_dir;
        dst->is_markdown = is_md;
    }
    closedir(dir);

    if (count > 1) {
        qsort(out_entries, count, sizeof(sd_file_entry_t), compare_entries);
    }
    *out_count = count;
    return ESP_OK;
}

esp_err_t sd_storage_read_file(const char *full_path,
                               char **out_buf,
                               size_t *out_len,
                               size_t max_bytes)
{
    if (!full_path || !out_buf) return ESP_ERR_INVALID_ARG;
    *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!s_sd_card) return ESP_ERR_INVALID_STATE;

    struct stat st;
    if (stat(full_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return ESP_ERR_NOT_FOUND;
    }
    if ((size_t)st.st_size > max_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }

    size_t sz = (size_t)st.st_size;
    char *buf = (char *)heap_caps_malloc(sz + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = (char *)malloc(sz + 1);
    }
    if (!buf) return ESP_ERR_NO_MEM;

    FILE *fp = fopen(full_path, "rb");
    if (!fp) {
        free(buf);
        return ESP_FAIL;
    }
    size_t read_n = (sz > 0) ? fread(buf, 1, sz, fp) : 0;
    fclose(fp);

    buf[read_n] = '\0';
    *out_buf = buf;
    if (out_len) *out_len = read_n;
    return ESP_OK;
}

esp_err_t sd_storage_write_file_atomic(const char *full_path,
                                       const void *data,
                                       size_t len)
{
    if (!full_path || (!data && len > 0)) return ESP_ERR_INVALID_ARG;
    if (!s_sd_card) return ESP_ERR_INVALID_STATE;

    char tmp_path[384];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", full_path);
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) {
        return ESP_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        ESP_LOGE(TAG, "Failed to open tmp file %s: %s", tmp_path, strerror(errno));
        return ESP_FAIL;
    }

    size_t written = (len > 0) ? fwrite(data, 1, len, fp) : 0;
    int flush_rc = fflush(fp);
    int fd = fileno(fp);
    if (fd >= 0) fsync(fd);
    fclose(fp);

    if (written != len || flush_rc != 0) {
        unlink(tmp_path);
        return ESP_FAIL;
    }

    // FATFS rename fails if destination exists on some configs -> unlink first after tmp is fsynced
    unlink(full_path);
    if (rename(tmp_path, full_path) != 0) {
        ESP_LOGE(TAG, "rename(%s -> %s) failed: %s", tmp_path, full_path, strerror(errno));
        return ESP_FAIL;
    }
    return ESP_OK;
}
