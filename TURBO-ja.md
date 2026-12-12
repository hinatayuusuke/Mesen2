# Mesen2 Turbo  Windows x64 / RetroArch

[libretro/MesenCE の 10c91dd](https://github.com/libretro/MesenCE/commit/10c91ddd0785f371f36c6e287a95ce8563ad6670) に、[Mesen2 等速音声版の 0c64d6c](https://github.com/hinatayuusuke/Mesen2/commit/0c64d6ce707d4e790d31a914abf8194a455130c4) のNES音声処理を移植しました。スタンドアロン版のブランチはそのまま使えます。

## 導入

1. 64ビット版RetroArchを終了します。ZIP内の `cores/mesen2_turbo_libretro.dll` をコアのディレクトリへ、`info/mesen2_turbo_libretro.info` をコア情報のディレクトリへコピーします。実際の場所は「設定 → ディレクトリ」で確認できます。
2. FDSの場合は手元の `disksys.rom` をシステム／BIOSディレクトリに配置します。ROMとBIOSは同梱していません。
3. 「コアをロード」で **Mesen2 Turbo** を選んでゲームを開きます。初期状態は等速です。ポート1の **R3** を1回押すと2倍速、もう1回押すと等速になります。長押しで繰り返し切り替わることはありません。

## クイックメニュー → コアオプション

| 分類 | 項目 | 設定 |
|---|---|---|
| System | NES Turbo | Onでトグルと自動解析を有効化。Offで等速に戻し、ボタンを通常のゲーム入力に戻します。 |
| System | NES Turbo Speed | 1、1.5、2、2.5、3、4倍。初期値は2倍です。 |
| Input | NES Turbo Toggle | ポート1のRetroPadの16ボタンから1つ選びます。初期値はR3です。 |

物理ボタンを変更する場合は「クイックメニュー → コントロール → ポート1のコントロール」で希望するボタンに **NES Turbo Toggle** を割り当てます。元の割り当てを解除してリマップを保存してください。選択したRetroPadボタンは有効時にトグル専用になります。Aや方向キーに割り当てると、元のゲーム操作には使えません。

RetroArch標準の早送りを同時に使うと、コアへの呼び出し自体が速くなります。音声等速の確認時は標準の早送り、先読み、巻き戻しをオフにしてください。

## 対応範囲と解析データ

- 等速音声の対象は対応するNTSC版NES・FDSです。FDS版スーパーマリオなどは対象イメージを識別して内蔵設定を使います。FDSの汎用解析はありません。
- 対象のiNES形式のNROM、MMC1、MMC3では、プレイ中に自動で音声処理を記録し、別のエミュレーターで2・3・4倍速を検証します。手動解析の操作はありません。初回は曲の鳴る場面をしばらくプレイしてください。ゲームによっては設定が作成されません。
- 未対応の曲、解析完了前、再現できないDMC再生などではゲーム側の音声を倍速で出力します。等速音声が有効になるとログに `normal-speed driver active` と表示されます。
- 解析結果はコアが使うセーブ先の `TurboAudio/<ROMのSHA-1>.zip` に保存されます。コア別・機種別の保存設定により親フォルダは変わります。既存版の同じROMのZIPは展開せずにこの場所にコピーできます。上書きする場合は事前にバックアップしてください。解析記録を含むため、ZIPが数十MBになることがあります。
- ステート読み込み時は解析中の区間と一時音声をリセットします。別のコアやスタンドアロン版のステートとの互換性は保証されません。

## ビルドとテスト

Windowsでは、Visual StudioのC++ v143 x64ビルドツールとWindows SDKがあれば、リポジトリ直下で次を実行できます。.NET SDKやMinGWは不要です。

```powershell
powershell -ExecutionPolicy Bypass -File .\Build-Win64Libretro.ps1
```

個別ボタン・ビットマスク両方式のテスト後、`build\win64-libretro\Mesen2-Turbo-Win64.zip` にDLL・コア情報・説明書をまとめます。中間ファイルはスタンドアロン版と分離しています。C++ソースはUTF-8として読み込み、既存の警告は表示しつつエラー扱いを解除しています。

ソースは [mesence-turbo-libretro](https://github.com/hinatayuusuke/Mesen2/tree/mesence-turbo-libretro) です。ライセンスは同梱の LICENSE を参照してください。LinuxでMinGW-w64のPOSIX版を使い、リポジトリ直下から次を実行します。

```sh
make -f Makefile.libretro -j4 HAVE_LTO=0 MESENFLAGS=-O2 CC=x86_64-w64-mingw32-gcc-posix CXX=x86_64-w64-mingw32-g++-posix
x86_64-w64-mingw32-strip --strip-unneeded mesen2_turbo_libretro.dll
x86_64-w64-mingw32-g++-posix -std=c++17 -DRETRO_IMPORT_SYMBOLS -ILibretro -O2 -static Libretro/tests/turbo_smoke.cpp mesen2_turbo_libretro.dll -o smoke.exe
```

Windowsの空のテストフォルダにDLLと実行ファイルをコピーし、`./smoke.exe` と `./smoke.exe mask` を実行します。検証プログラムは独自のフレーム計測用ROMを作成し、全倍率、トグル、割り当て変更、無効化、音声サンプル数、映像、入力、ステート保存・復元を確認します。市販ROMを使いません。
