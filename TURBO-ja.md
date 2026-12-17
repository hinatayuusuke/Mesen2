# Mesen2 Turbo  Linux x86-64・Windows x64 / RetroArch

[libretro/MesenCE の 10c91dd](https://github.com/libretro/MesenCE/commit/10c91ddd0785f371f36c6e287a95ce8563ad6670) に、[Mesen2 等速音声版の 0c64d6c](https://github.com/hinatayuusuke/Mesen2/commit/0c64d6ce707d4e790d31a914abf8194a455130c4) のNES音声処理を移植しました。スタンドアロン版のブランチはそのまま使えます。

## 導入

1. 64ビット版RetroArchを終了します。ZIP内の `cores/mesen2_turbo_libretro.so`（Windows版は `mesen2_turbo_libretro.dll`）をコアのディレクトリへ、`info/mesen2_turbo_libretro.info` をコア情報のディレクトリへコピーします。実際の場所は「設定 → ディレクトリ」で確認できます。
2. FDSの場合は手元の `disksys.rom` をシステム／BIOSディレクトリに配置します。ROMとBIOSは同梱していません。
3. 「コアをロード」で **Mesen2 Turbo** を選んでゲームを開きます。初期状態は等速です。ポート1の **R3** を1回押すと2倍速、もう1回押すと等速になります。長押しで繰り返し切り替わることはありません。

## クイックメニュー → コアオプション

| 分類 | 項目 | 設定 |
|---|---|---|
| System | NES/SNES Turbo | 全体のスイッチ。初期値はOnです。Offにすると等速に戻り、自動解析と音声補正を停止してボタンを通常のゲーム入力に戻します。 |
| System | NES/SNES Turbo Speed | 1、1.5、2、2.5、3、4倍。初期値は2倍です。 |
| Audio | Audio Auto Analysis | 自動解析・追加解析と保存を行います。初期値はOnです。Offでは既存の解析ファイルを更新しません。 |
| Audio | Normal Speed Audio | 倍速時に内蔵設定や保存済みの解析結果を使って音声を等速に保ちます。初期値はOnです。Offでは音声もゲームと一緒に速くなります。 |
| Video | Aspect Ratio | NES・FDS・SNES用。Auto（初期値）は従来の比率を維持します。Pixel Perfectは元のドットを正方形で表示します。 |
| Input | NES/SNES Turbo Toggle | ポート1のRetroPadの16ボタンから1つ選びます。初期値はR3です。 |
| Input | NES/SNES Turbo Toggle Exclusive | 初期値はOffで、トグルと元の操作を兼用します。Onにすると従来どおりトグル専用になります。 |

音声設定はゲーム中に個別に切り替えられます。解析結果を固定して使うには **Audio Auto Analysis** だけをOffにします。解析と保存だけ行い、ゲームと同じ倍率で音を聴くには **Normal Speed Audio** だけをOffにします。両方をOffにしても、NES/SNES TurboがOnなら倍速操作を使えます。

画面比率を反映するには、RetroArchの「設定 → 映像 → スケーリング → アスペクト比」を **Core Provided（コア提供）** にしてください。ゲーム中に切り替えられます。Pixel Perfectでは、NES・FDSでは切り取りなしで256×240（16:15）、上下を8ドットずつ切り取ると256×224（8:7）になります。SNESでは切り取りなしの通常解像度が256×239で、高解像度時も同じ比率です。

ドットを均一な大きさでくっきり表示するには、RetroArch側で整数倍スケーリングをオン、バイリニアフィルタリングとシェーダーをオフにし、コア側のNTSC FilterをDisabledにします。

物理ボタンの変更は「クイックメニュー → コントロール → ポート1のコントロール」で行います。兼用時は元の操作名が残り、例えばAを選ぶと押すたびにA入力と倍速切り替えが同時に行われます。FDSのディスク操作などと重なる場合は、R3を使うか **NES/SNES Turbo Toggle Exclusive** をOnにしてください。専用時の操作名は機種に応じて **NES Turbo Toggle** または **SNES Turbo Toggle** です。

RetroArch標準の早送りを同時に使うと、コアへの呼び出し自体が速くなります。音声等速の確認時は標準の早送り、先読み、巻き戻しをオフにしてください。

## スーパーファミコンの等速音声

- Linux版で『ファイナルファンタジーV』日本版、『ファイナルファンタジーVI』日本版、『ロマンシング サ・ガ』日本版 Rev 1、『ロマンシング サ・ガ2』日本版、『ドラゴンクエストV 天空の花嫁』日本版、『ドラゴンクエストVI 幻の大地』日本版、『新桃太郎伝説』日本版 Rev 1、『ヘラクレスの栄光III 神々の沈黙』日本版、『ダークハーフ』日本版、『FEDA』日本版、『旧約・女神転生』日本版 Rev 1を確認しました。初回は **Audio Auto Analysis** と **Normal Speed Audio** をOnにしてゲームを始め、音楽が流れるまで進めてください。FFVはタイトルの演出中に無音の時間があります。
- 追加確認した日本版は『ファイナルファンタジーIV』Rev 1、『ロマンシング サ・ガ3』Rev 1、『クロノ・トリガー』です。FFIVは1バイト単位の曲転送を識別します。ロマサガ3とクロノ・トリガーは、FFVIと異なる転送終了の合図を使います。旧版で作成したZIPがある場合は自動解析をOnにして起動から曲の転送を通してください。
- 日本版『聖剣伝説2』は従来のEcho方式を使います。日本版『ドラゴンクエストI・II』は同じZIPで両方の冒険に対応します。初回は起動からゲーム選択画面まで進めてください。日本版『ドラゴンクエストIII』はDQ6と同じカウンタ方式です。
- 日本版『真・女神転生』Rev 1と『真・女神転生II』Rev 2では、起動からタイトル画面まで進めて解析してください。初代は効果音の送信先を順に切り替え、IIはポート0を使います。どちらも旧約・女神転生とは異なる転送手順です。
- 旧約・女神転生では、ⅠとⅡで同じ解析結果を使います。旧版で作成した解析ZIPがある場合は **Audio Auto Analysis** をOnにして、起動からⅠ・Ⅱの選択画面まで進めてください。以前の誤判定は再解析で更新されます。ステートから始めた場合は選択画面のカーソルを左右に数回動かしてBGMを少し流してください。
- 曲の再生・停止はポート0、効果音はポート1で個別に応答を確認します。楽曲転送中はポート1のデータを効果音として再生せず、転送完了と音源の応答を待って同期します。
- FEDAでは、起動後に最初の曲が流れるまで進めてください。途中のステートからも、BGMが流れている場面で解析できます。
- FEDAの音源ドライバ（IKUM0507）ではメインCPUが毎フレーム楽譜を読みます。識別情報と通信を照合し、演奏命令と音源の状態が一致することを確認したうえで、再生専用のCPUとメモリで演奏処理を等速に保ちます。効果音はゲーム中の操作やイベントに合わせて開始します。この処理は日本版FEDAのドライバに合わせたもので、ほかのCPU主導型の作品は未検証です。
- ダークハーフでは起動後の音楽で自動解析できます。セーブエリア選択画面からステートを復元した場合は、ゲームを開始して森のBGMが流れるまで進めてください。ポート0と1で別々に切り替わる最上位ビットと応答を調べ、カーソル音の `0x00` も有効な命令として再生します。楽曲・音色の転送中は再生用の音源で前の曲を続け、転送完了時に同期します。
- ヘラクレスの栄光IIIの初回はタイトルまで進めてください。途中のステートから解析する場合は、コマンドメニューでカーソルを上下に数回動かしてからBGMを少し流してください。
- ヘラクレスの栄光IIIではポート0と1の応答を個別に照合します。待機中のゼロの書き込みと応答待ちの再送を除き、同じ効果音が交互に届いた場合はそれぞれ再生します。楽曲や音色の転送中は区切りの合図を確認してから再生用の音源を同期します。
- ロマサガ2はFFV・ロマサガ1と同じ通信方式を使います。初回はタイトルか主人公の性別選択画面でBGMを少し流してください。途中のステートから解析する場合は、性別選択画面でカーソルを左右に動かしても検出できます。すでに作成した解析ZIPはそのまま利用できます。
- ロマサガ2のメニューでは、ポート0だけに効果音の命令が届きます。音源から同じ値の応答が返り、ゲーム側がポート0をゼロに戻すことを確認してから再生します。
- FFVIの初回はタイトルか冒頭の「魔大戦」の場面で曲を少し流してください。解析用ZIPがない状態で途中のステートから始めた場合は、戦闘に入るなどして曲が切り替わると解析できます。
- FFVIでは7ビットの連番と2・3バイト単位の転送を識別します。戦闘開始時の転送にも対応し、ポート1、ポート0の順に書き込まれる終了指示と、通常の音声命令を区別します。カーソル音や戦闘効果音は音源側が命令を受け取った後で次の音を送ります。
- DQ5の初回は起動時のロゴを進め、冒険の書の作成や名前入力の画面でBGMを少し流してください。起動後のステートから解析する場合は、決定音などの通信が発生すると検出できます。FFV・ロマサガ1の既存ZIPはそのまま使えます。
- DQ5ではポート0の送信ビットと応答ビットを交互に切り替える方式を検出します。3バイト単位のデータ転送と通常命令を区別し、効果音が終了したかどうかを調べる処理はゲーム側だけで実行します。
- DQ6の初回はタイトルか名前入力の画面でBGMを少し流してください。解析用ZIPがない状態で名前入力のステートを読み込んだ場合は、文字を決定して効果音を鳴らすと解析できます。
- DQ6ではポート0で8ビットの連番を照合し、2バイトと3バイトのデータを順に再生用の音源へ送ります。短い効果音の転送中もBGMを等速で進めます。大きな転送で未処理の通信が256件を超えると、音声バッファの区切りでゲーム側の音源状態を取り込みます。
- 新桃太郎伝説の初回はタイトルか「はじめる」の画面でBGMを少し流してください。起動後のステートから解析する場合は「はじめる」の画面でカーソルを右、左と動かしてください。
- 新桃太郎伝説ではポート0と1で最上位ビットを反転する応答を検出します。応答待ちの再送は一度だけ再生し、カーソル移動や会話で同じ効果音が続く場合は各回の音を鳴らします。楽曲や音色の転送中はデータを効果音として扱わず、転送終了時に音源を同期します。
- **Audio Auto Analysis** がOnのときは、保存済みの方式と並行して別の通信方式も調べます。転送の完了や複数回の応答など、各方式に必要な条件を満たした候補を音源で検証します。再検証が終わるまでは既存のZIPを保持します。Offでは別方式の探索と保存を行いません。
- 応答の停止や転送のタイムアウト、曲の切り替え後にゲーム側だけで音が鳴り続ける異常を検出すると、ゲーム側の音声に戻します。自動解析がOnなら新たな通信から再判定します。同じ実行中に3回失敗した場合は再試行を止めます。リセット、ステート復元、自動解析の切り替えで再試行回数をリセットできます。
- メインCPUとの通信を観察し、音源ドライバの応答方式を検出します。楽曲・音色の連続転送や短い命令の応答を確認し、複製したSPC700・DSPの出力、プログラムカウンタ、音声RAMをゲーム側と等速で照合します。音声が出ているバッファで約0.25秒分の一致を確認すると、セーブ先の `TurboAudio/<ROMのSHA-1>.zip` に通信方式を記録します。SNES用のZIPにはROMや楽曲、RAMの内容は含みません。
- 倍速中もゲーム側のSPC700は通常どおりCPUに応答します。出力用SPC700には効果音などの命令を順に渡し、音楽を実時間で進めます。曲や音色の転送が完了した時点で音源の状態を取り込み直します。短い場面では曲が終わる前に次の曲へ移ります。
- トグルで等速に戻った後も再生位置を維持します。ステート復元、リセット、適用のOffで複製を破棄し、再開時はゲーム側の音声状態から始めます。ステート内に保存されるのはゲーム側の再生位置です。
- 未解析時や応答のタイムアウト時はゲーム側の音声を使います。全タイトルに共通の通信規約はありません。別方式のドライバ、連続ストリーミング、MSU-1、スーパーゲームボーイ、単体SPCファイルは今回の等速音声の対象外です。

## NES・FDSの対応範囲と解析データ

- 等速音声の対象は対応するNTSC版NES・FDSです。FDS版スーパーマリオなどは対象イメージを識別して内蔵設定を使います。FDSの汎用解析はありません。
- 対象のiNES形式のNROM、MMC1、MMC3、VRC2c、VRC4、VRC6bでは、プレイ中に自動で音声処理を記録し、別のエミュレーターで2・3・4倍速を検証します。手動解析の操作はありません。初回は曲の鳴る場面をしばらくプレイしてください。ゲームによっては設定が作成されません。
- 未対応の曲、解析完了前、再現できないDMC再生などではゲーム側の音声を倍速で出力します。等速音声が有効になるとログに `normal-speed driver active` と表示されます。
- 解析結果はコアが使うセーブ先の `TurboAudio/<ROMのSHA-1>.zip` に保存されます。コア別・機種別の保存設定により親フォルダは変わります。既存版の同じROMのZIPは展開せずにこの場所にコピーできます。上書きする場合は事前にバックアップしてください。解析記録を含むため、ZIPが数十MBになることがあります。
- ステート読み込み時は解析中の区間と一時音声をリセットします。別のコアやスタンドアロン版のステートとの互換性は保証されません。

## コナミ VRC2c

- 『がんばれゴエモン外伝 きえた黄金キセル』日本版 Rev 1 で動作を確認しました。Mapper 25、Submapper 3、8 KiBのカートリッジRAMを持つ構成が対象です。同じMapper 25のVRC4や、チップを特定できない構成には適用しません。
- 初回は等速で「はじめる」から文字速度選択、冒頭イベントまで進めてください。タイトル画面だけで作ったZIPには、曲変更や効果音の情報が不足することがあります。未解析の場面で一時的に倍速音声に戻った場合も、プレイ中に追加解析を続けます。再生中の設定と両立しない更新は等速に戻すと反映されます。
- 音声用のCPUは、曲と効果音の指示を受けるたびにその時点のバンク配置を復元します。DMCサンプルは固定の上位16 KiBから読みます。ループ・IRQを使用するDMCは対象外です。
- VRC2c用のZIPには `MesenTurboAudio7` 形式を使用します。他のマッパーの既存ZIPはそのまま利用できます。

## コナミ VRC4

- 『がんばれゴエモン外伝2 天下の財宝』日本版（Mapper 21、Submapper 2、VRC4c）で確認しました。初回はタイトル画面から名前入力まで等速で進めると、解析結果を自動で保存します。
- Mapper 21・23・25のうち、Submapper 1・2と判定できるVRC4a〜fを解析対象にします。PRG ROMは32〜256 KiB（16 KiB単位）、カートリッジRAMはなし、または8 KiBに対応します。自動解析の成否は各ゲームの音声処理によります。
- 曲や効果音の呼び出しごとに8 KiB単位のバンク配置とPRGモードを復元します。2つの入口を交互に使う音声処理と、待ち時間を指定して曲を切り替える処理に対応します。
- DMCはPRG ROM末尾の16 KiBが固定配置された状態で、ループやIRQを使わずに再生する場合が対象です。解析結果はVRC4専用の `MesenTurboAudio8` 形式で保存します。

## コナミ VRC6b

- 『魍魎戦記MADARA』日本版（Mapper 26、Submapper 0）では、タイトルからスタートして曲が流れる場面まで進めてください。初回は「Audio Auto Analysis」をOnにします。戦闘曲などのDMC再生も追加検証するには、そのままプレイを続けてください。
- 内蔵APUとVRC6の矩形波2音、ノコギリ波1音を同じ音声用CPUで再生します。ゲームの進行に合わせて曲変更と効果音の要求を渡し、定期更新を等速に保ちます。音声用のRAMはゲームのセーブRAMから独立しています。
- 対象はPRG ROMが32〜256 KiB（16 KiB単位）、PRG RAMが0または8 KiBのMapper 26、Submapper 0です。Mapper 24は等速音声の対象外です。DMCは末尾の固定8 KiB内で、ループとDMC IRQを使わないサンプルが対象です。定期更新中の割り込みはMADARAで確認した画面更新経路だけに対応し、未確認の経路ではゲーム側の音声に戻します。
- 解析ZIPには拡張音源の記録を含む `MesenTurboAudio9` 形式を使います。VRC2c・VRC4を含む従来形式は変更していません。

## Linux版のビルドと回帰テスト

リポジトリ直下で実行します。次の音声テストは独自のテスト用ROMを生成し、解析と適用の4通りの組み合わせ、倍速中の音程、保存済みZIPの再利用を検査します。

```sh
make -f Makefile.libretro -j4 platform=unix HAVE_LTO=0 MESENFLAGS="-O1 -DLIBRETRO"
g++ -std=c++17 -O2 -ILibretro Libretro/tests/turbo_audio_options.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o turbo_audio_options
./turbo_audio_options "$(mktemp -d)/audio"
# VRC6bの矩形波1、矩形波2、ノコギリ波を1音ずつ検査
for voice in 1 2 3; do ./turbo_audio_options "$(mktemp -d)/audio" "$voice" || exit 1; done
```

以下のテストでは各ROMのパスを手元のファイルに合わせてください。

```sh
g++ -std=c++17 -ILibretro Libretro/tests/goemon_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o goemon_audio
./goemon_audio /path/to/goemon.nes "$(mktemp -d)/goemon"
```

初回の自動解析、ZIPの再読込、文字速度選択時のカーソル音、戦闘ステートの復元、攻撃から勝利後までの音声出力を検査します。判定には入力の有無による音声データの差、無音の有無、等速音声の作動・中断ログを使います。

『ゴエモン外伝2』では、初回のタイトル画面で作成したZIPを読み直し、名前入力時のBGMを等速時と比較します。1.5・2・2.5・3・4倍速でのカーソル音と、2倍速での冒頭イベントの等速音声も検査します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/goemon2_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o goemon2_audio
./goemon2_audio /path/to/goemon2.nes "$(mktemp -d)/goemon2"
```

『MADARA』では新規ゲームから戦闘まで進み、生成したZIPを再読込します。戦闘待機中のBGMを1.5・2・2.5・3・4倍速で等速時と比較し、2倍速で遭遇・攻撃・勝利・フィールド復帰の音声出力、トグル操作とステート復元を検査します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/madara_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o madara_audio
./madara_audio /path/to/madara.nes "$(mktemp -d)/madara"
```

### 追加検証した日本版RPG（Linux）

初回は **Audio Auto Analysis** をOnにし、起動から音楽の流れる場面まで進めます。ステートから開始すると、判定に必要な曲の転送が終わっている場合があります。共通の方式を使う作品でも、解析ZIPはROMごとに作成されます。

| 作品 | 等速音声の処理 |
| --- | --- |
| 幕末降臨伝ONI、鬼神降臨伝ONI | 転送の残り語数と応答を照合し、曲の開始時に集中する音量変更を順に処理 |
| 弁慶外伝 沙の章 | 曲、効果音、制御の送信先を区別。無音に切り替わる転送にも対応 |
| ダークロウ | 音源が毎フレーム受け取る信号を等速で再現 |
| 伝説のオウガバトル | 再生側の音源が返す番号で次の命令を送信 |
| エルナード | 転送終了時のアドレスとカウンタを確認 |
| エストポリス伝記II | 2つのポートに同じ命令を書き込む方式に対応 |
| レナス 古代機械の記憶 | 反転する応答を使い、音色の転送と効果音を区別 |
| レナスII 封印の使徒、ミスティックアーク | 共通の転送手順に対応。応答カウンタの途中で他方式に切り替わる誤判定を防止 |
| ライブ・ア・ライブ | FFVI系の処理にシナリオ切替時の短い制御命令を追加 |
| メタルマックスリターンズ | 曲の転送直後に効果音を受け付ける場合の終了判定を追加 |

テストは起動・序盤・メニュー等の選定場面で実施しています。5種類の倍率でBGMを等速時と比較し、2倍時のゲーム側のステート一致、解析をOffにした再起動後の4倍速操作を検査します。レナスは次のイベント音が混ざらない区間で比較します。

### SNESの一括回帰テスト（Linux）

Python 3、g++、makeを使います。リポジトリ直下で実行してください。次のテストでは登録した全方式の識別、誤判定、応答停止、転送中断、再解析の上限を模擬通信で検査します。ROMは不要です。

```sh
python3 Libretro/tests/run_snes_audio.py --protocols-only
```

実ROMで検証する場合は、手元のROMフォルダを指定します。次のコマンドでコアをビルドし、模擬通信と実ROMのテストをまとめて実行できます。

```sh
make -f Makefile.libretro -j4 HAVE_LTO=0 MESENFLAGS=-O2 test-snes-audio ROM_DIR="/path/to/roms" SNES_TEST_FLAGS="--extended --jobs 2"
```

ビルド済みのコアを使う場合は次のように指定します。

```sh
python3 Libretro/tests/run_snes_audio.py /path/to/roms --core ./mesen2_turbo_libretro.so --extended --jobs 2
```

- テストに登録した日本版のリビジョンをSHA-1で照合します。対象は指定フォルダ以下の `.sfc` と `.smc` です。512バイトのヘッダーがある場合は一時コピーから取り除きます。テスト用のセーブデータと解析結果は一時フォルダに分離します。
- FFVとロマサガ1は片方だけでも実行できます。旧約・女神転生では旧版の誤判定ZIPを再現し、自動解析Offでの保持、Onでの修正、再起動後の利用を追加で検証します。
- `--extended` は戦闘、オープニング、マップなど既存テストの追加シナリオを実行します。聖剣伝説2では冒頭の川辺を往復し、静止時との差から連続効果音を検査します。`--jobs` は同時に実行する本数です。省略時は1本ずつ実行します。
- 不足タイトルは `SKIP` と表示します。`--require-all` を指定すると不足も失敗になります。対象が0本、またはテスト失敗の場合は終了コードが0以外になります。
- GitHub Actionsでは模擬通信だけを検査します。実ROMはローカルでのみ使用します。

### SNESの個別テスト

SNESのテストには日本版FFVとロマンシング サ・ガ Rev 1を指定します。解析ZIPの作成・再読込、等速と5倍率の音声スペクトル、同じゲームフレーム数でのステート一致、メニュー効果音、トグルの兼用・排他、画面比率を検査します。`--battle` を付けるとFFVのオープニングから最初のゴブリン戦まで進めて曲変更時の音声出力を確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/snes_turbo_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o snes_turbo_audio
./snes_turbo_audio /path/to/ff5.sfc /path/to/rs1-rev1.sfc "$(mktemp -d)/snes" --battle
```

DQ5のテストでは、冒険の書の作成から名前入力まで進めて解析ZIPを生成します。再読込後に全5倍率のBGM、決定音、等速と2倍速のゲーム状態の一致を検査し、城の会話から船内までの音声出力を4倍速で確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/dq5_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o dq5_audio
./dq5_audio /path/to/dq5.sfc "$(mktemp -d)/dq5"
```

新桃太郎伝説のテストでは、日本版 Rev 1で解析ZIPを生成し、解析をオフにして再読込します。「はじめる」の画面で全5倍率のBGM、等速と2倍速のゲーム状態の一致、左右のカーソル移動音を確認します。4倍速では開始後の無音区間、文字送りの効果音、伐折羅王の間でのBGMを検査します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/momotaro_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o momotaro_audio
./momotaro_audio /path/to/shin-momotaro-rev1.sfc "$(mktemp -d)/momotaro"
```

FFVIのテストでは、日本版で解析ZIPを作成し、自動解析をオフにして再読込します。冒頭のBGMを全5倍率で等速時と比較し、等速と2倍速で同じゲームフレーム数を進めた後のステートが一致することを検査します。`--battle` を付けるとナルシェまで進み、メニューのカーソル音と、初戦から勝利して町に戻るまでの4倍速での音声出力も確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/ff6_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o ff6_audio
./ff6_audio /path/to/ff6.sfc "$(mktemp -d)/ff6" --battle
```

ロマサガ2のテストでは、日本版で解析ZIPを生成し、自動解析をオフにして再読込します。主人公の性別選択画面で全5倍率のBGMを等速時と比較し、ゲーム状態の一致、左右のカーソル移動・決定・取消の効果音と音声補正の継続を検査します。`--battle` を付けると4倍速で酒場の語りから最初の戦闘と洞窟への復帰まで確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/rs2_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o rs2_audio
./rs2_audio /path/to/rs2.sfc "$(mktemp -d)/rs2" --battle
```

DQ6のテストでは、日本版で解析ZIPを生成し、自動解析をオフにして再読込します。名前入力画面で全5倍率のBGM、等速と2倍速のゲーム状態の一致、文字決定音とBGMの継続を検査します。`--opening` を付けると、起動後に4倍速に切り替え、冒険の書の作成から焚き火の会話までの音声出力を確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/dq6_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o dq6_audio
./dq6_audio /path/to/dq6.sfc "$(mktemp -d)/dq6" --opening
```

ヘラクレスの栄光IIIのテストでは、日本版で解析ZIPを作成し、自動解析をオフにして再読込します。冒頭の部屋で全5倍率のBGMと等速・2倍速でのゲーム状態を比較し、同じ効果音を交互に鳴らす4回のメニュー移動を検査します。4倍速でのタイトルからゲーム開始時の曲の切り替えも確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/heracles3_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o heracles3_audio
./heracles3_audio /path/to/heracles3.sfc "$(mktemp -d)/heracles3"
```

ダークハーフのテストでは、日本版で解析ZIPを作成し、自動解析をオフにして再読込します。森での全5倍率のBGM、等速と2倍速でのゲーム状態、セーブエリア選択画面の連続したカーソル音4回、4倍速での起動から森までの音声切り替えを確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/darkhalf_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o darkhalf_audio
./darkhalf_audio /path/to/darkhalf.sfc "$(mktemp -d)/darkhalf"
```

FEDAのテストでは、日本版で解析ZIPを作成し、自動解析をオフにして再読込します。冒頭曲を全5倍率で等速時と比較し、等速と2倍速でのゲーム状態の一致と、4倍速でのタイトルからゲーム開始時の曲の切り替えを検査します。`--map` を付けると、序盤の戦闘演出を経てエリア1のマップに進み、全5倍率のマップ曲と移動時の効果音も確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/feda_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o feda_audio
./feda_audio /path/to/feda.sfc "$(mktemp -d)/feda" --map
```

旧約・女神転生のテストでは、日本版 Rev 1で解析ZIPを作成し、自動解析をオフにして再読込します。ⅠとⅡそれぞれで全5倍率のBGM、等速と2倍速でのゲーム状態を比較します。4倍速で選択画面のカーソル音4回、Ⅰの曲変更、Ⅱの無音区間と曲の再開も確認します。

```sh
g++ -std=c++17 -O2 -ILibretro Libretro/tests/kmt_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o kmt_audio
./kmt_audio /path/to/kmt.sfc "$(mktemp -d)/kmt"
```

## Windows版のビルドとテスト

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
