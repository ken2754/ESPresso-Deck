#!/usr/bin/env python3
"""
ESPresso-Deck 用 Google Drive OAuth 2.0 Refresh Token 生成スクリプト

- 任意の Google Drive フォルダ（既存フォルダ含む）を双方向同期するため、
  Google Drive API v3 の 'https://www.googleapis.com/auth/drive' スコープを使用します。
- 生成された token.json の内容を ESPresso-Deck の SoftAP 設定ポータル
  (SSID: ESPresso-Deck-Setup / http://192.168.4.1) の 'Google OAuth Token JSON' 欄へ
  貼り付けて登録してください。

注意: credentials.json および token.json は .gitignore で除外されています。
絶対にリポジトリへコミットしないでください。
"""

import os
import sys
from google_auth_oauthlib.flow import InstalledAppFlow

SCOPES = [
    "https://www.googleapis.com/auth/drive",
    "https://www.googleapis.com/auth/calendar",
    "https://www.googleapis.com/auth/tasks",
]


def main() -> None:
    creds_file = os.getenv("CREDENTIALS_PATH", "credentials.json")
    output_token_file = os.getenv("TOKEN_OUTPUT_PATH", "token.json")

    if not os.path.exists(creds_file):
        print(f"エラー: OAuth クライアント情報ファイル '{creds_file}' が見つかりません。")
        print("Google Cloud Console (APIとサービス > 認証情報) で Google Drive API を有効化し、")
        print("OAuth 2.0 クライアント ID（種類: デスクトップアプリ）の JSON をダウンロードして")
        print(f"このディレクトリに '{creds_file}' として配置してください。")
        sys.exit(1)

    print("ESPresso-Deck 用 Google Drive OAuth 2.0 認証フローを開始します...")
    print("要求スコープ:")
    for scope in SCOPES:
        print(f"  - {scope}")

    flow = InstalledAppFlow.from_client_secrets_file(creds_file, SCOPES)
    # access_type='offline' + prompt='consent' で refresh_token を確実に取得
    creds = flow.run_local_server(port=0, access_type="offline", prompt="consent")

    if not creds.refresh_token:
        print("\n警告: refresh_token が取得できませんでした。")
        print("Google アカウントのアクセス権管理から既存アプリ連携を解除し、再度実行してください。")

    with open(output_token_file, "w", encoding="utf-8") as f:
        f.write(creds.to_json())

    print(f"\n認証に成功しました！ トークンが '{output_token_file}' に保存されました。")
    print("-" * 64)
    print("【次のステップ】")
    print("1. ESPresso-Deck で SoftAP 設定ポータルを起動します")
    print("   (ロータリー UP を押しながら起動、またはエディタで Ctrl+Shift+W)")
    print("2. スマホ・PC から 'ESPresso-Deck-Setup' に接続し、http://192.168.4.1 を開きます。")
    print(f"3. '{output_token_file}' の全内容をコピーし、'Google OAuth Token JSON' 欄へ貼り付けます。")
    print("4. 'Google Drive フォルダ' 欄に同期先フォルダ ID / URL / フォルダ名を入力して保存します。")
    print("-" * 64)


if __name__ == "__main__":
    main()
