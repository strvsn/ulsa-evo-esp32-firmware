# 出荷成績書 wire contract v1

この文書・golden fixtureは3repoで同じ内容を保持する。既存CLI・工場判定・EEPROM形式は変更しない。公開比較はユーザー指定の基準風速REFを用いる。

## Report（288B固定・LE・IEEE754 float32）

| Offset | 内容 |
|---|---|
| 0..15 | magic ASCII USR1(4), schema=1(u8), policy(u8: 0 unknown/1 EVO Basic 0..25), length=288(u16), generation(u32), CRC32(u32) |
| 16..55 | SN(6), UID(12: CLI表示のhex順), 出荷年(u16), 月/日/時/分(u8各), product(u8), model/destination(ASCII各1), product revision(u8), FW version/revision(u32各), equipment=1/inspector=1(u8各), reserved0(2) |
| 56..71 | recordFlags(u16), required/validPassed/mismatch masks(u16各:既存11工程順), validFields(u32), factoryResults(u16), reserved0(u16) |
| 72..119 | 初期wind/virtual temperature/direction RMSの3個×16B |
| 120..131 | 風洞temperature/humidity/pressure(float32各) |
| 132..275 | zero＋No1..4各0deg/45degの9個×16B |
| 276..287 | reserved0 |

CRC32はISO-HDLC（poly 0xEDB88320、init/final XOR 0xFFFFFFFF）。計算時offset12..15を0として全288Bを処理。電子署名ではない。

metric16B: reference/actual/tolerance(float32各), kind(u8: wind0/temp1/RMS2), reserved0(u8), factoryJudge(u8), specificationJudge(u8)。
point16B: reference/actual/tolerance(float32各), angle(u16: zero=0xFFFF, 他0/45), factoryJudge(u8), specificationJudge(u8)。
judge: UNKNOWN0/PASS1/FAIL2/NOT_APPLICABLE3。
metric windのtoleranceは製品仕様比較値、temp/RMSは既存検査基準。metric windおよびpointのtoleranceはpolicy1かつREF範囲0..25の有効値のみmax(abs(REF)*0.05,0.3)、比較対象外は0。temp/RMSのspecificationJudgeは有効値でNOT_APPLICABLE、欠損はUNKNOWNとし、factoryJudgeを検査結果に用いる。

recordFlags: bit0 identityRegistered,1 shipmentDateValid,2 acceptanceValid,3 acceptanceComplete,4 orientationAvailable,5 orientationLutReady。その他0。
factoryResults: bit0 initialWindPass,1 temperaturePass,2 directionPass,3 allInitialPass,4 orientationProcessPass,5 calibrationComplete。その他0。
validFields: metric bits0..2、environment bits3..5、point bits6..14。その他0。欠損数値は0をwireへ入れるがbitを立てず、UIはnull/未取得とし実測0扱いしない。
許容数値は有限値のみ。判定には表示丸めを適用しない。policy1の風速判定はabs(actual-REF)<=max(abs(REF)*0.05,0.3)、REF範囲0..25。範囲外/未知policyはNOT_APPLICABLE、欠損はUNKNOWN。欠損判定のtoleranceは0。
記録の有効性と数値の存在は別。製造record不明/不整合時に『出荷合格』『確認済み』を生成しない。過去の工場判定を製品仕様色へ流用しない。温度/風向の検査値を一般製品精度へ読み替えない。
model Bだけpolicy1。他の内部モデル/未知製品から0..50などへ推測拡張しない。
equipment/inspector=1は既存Tの定型記述（SVN-WT50, YOKOGAWA MT210, L-type Pitot-static tube, Hiroki Kono/StratoVision LLC）。個体EEPROMに保存された校正証明や校正期限を意味しない。

## I2C（REG_VERSION>=0x10）

0x1Aの6B read: [api1,state,requestSeq,page,lengthLo,lengthHi]。
0x1Aの4B write: [op,requestSeq,page,reserved0]。
op: PREPARE1/SELECT_PAGE2/CANCEL3。
state: IDLE0/PREPARING1/READY2/BUSY3/UNAVAILABLE4/INVALID5/CANCELLED6/ERROR7。
0x2Eの18B read: [echoRequestSeq,echoPage,payload16]。全18ページ。

PREPAREは直前statusと異なるseq（+1、uint8 wrap）で要求しpage0。READYの同seq/lengthを待つ。SELECTは同seqとpage0..17を指定し、header ackとwindow tagを確認して採用。全ページ取得後、同seq/READY/最終page/全長とpacketCRCを再確認する。その後、既存CANCELを同seq/page0で送り、同seq/CANCELLED/長さ0の応答まで確認して取得成功とする。これは転送終端で取得元を最終照合し、STM32側の取得処理を解放するためで、新しいopcodeは追加しない。
STM32はPREPARING中とSELECT/CANCEL受理時に取得元を照合する。READY中の常時全量照合は行わず、保存世代・保守状態・期限だけを軽量確認する。PREPAREから固定10秒の期限をPREPARING/READYおよび要求受理時に適用し、同seqの重複で延長しない。CANCELは有効なPREPARING/READYからのみCANCELLEDへ移行し、ERROR/UNAVAILABLE/BUSY等の失敗状態を成功応答へ上書きしない。既CANCELLEDへの同seq取消しは冪等。未知op/不正長/予約非0/不正pageはreport INVALIDだけで終わる。
既存設定のCMD_STATUS/LAST_ERROR/CMD_RESULT_SEQ/CFG_FLAGS/DATA_SEQはreportによって変更しない。IRQ内はqueue・RAM応答のみ。BOOT_RECOVERY/較正/設定/保存中は成績書を取得しない。I/O失敗の既存安全封じ込めは維持。
ESP側は通常計測更新後、1I2C操作/loopの状態機械で進める。10s deadline。失敗・全peer切断・状態失効時は、PREPAREを送った取得seqに対して取消しを最大1回だけ試み、元の失敗を保持して終了する。旧取得の後処理を終えてから新しい取得を始める。取消しの再試行やack待ちを続けず、バス障害で取消し不能でもSTM32側の期限で失効する。完了した取得の追加I2C処理や全量照合は行わない。NACK/短読等で計測backoff/detectedを変更しない。

## BLE（同一ULSA_WINDサービス）

Control UUID E147A12A-67FF-4249-930B-C35D372BA01A (READ/WRITE)。
Data UUID E147A12A-67FF-4249-930B-C35D372BA01B (READのみ)。
Capabilities8Bのbyte7bit1。interface revision0x0F。旧bit配置維持。
LOAD要求4B=[1,1,0,0]。
Control status20B: api(u8), state(u8), error(u8), flags0(u8), epoch(u32), length(u16), CRC(u32), schema(u8), stm32RegVersion(u8), reserved0(4)。
state: EMPTY0/LOADING1/READY2/ERROR3/STALE4。
error: OK0/UNSUPPORTED1/UNAVAILABLE2/BUSY3/I2C_FAILED4/INVALID_DATA5/TIMED_OUT6/CANCELLED7/INVALID_REQUEST8。

コールバックはI2C禁止。Control onReadはRAM statusを20Bへ設定。Data onReadは完成済みRAM bufferをepoch初回だけ設定し、後は最終peer切断まで消去/差替えない（全peer共通）。main loopからCharacteristic.setValueは呼ばない。同時LOADは集約、READYは再利用、未公開ERRORは再試行可。STALEは全peer切断後にのみ新epochで再生成できる。
STM32 reset、関連設定・較正・保存、保守/OTA/bridge移行等はstatusをSTALEにしblob保持。旧epoch jobの完成公開は禁止。
Appは専用タブの「本体から読み取る」を押した時だけLOADを送る。接続時・タブ表示時・タブ再表示時には自動取得せず、取得中の再押下を禁止する。LOAD→READY待ち→Data標準long-read→全長/schema/CRC→Control同epoch/READY/CRC再確認。各GATT操作2.5s、全体10s。切断/別個体/世代変更後の結果は捨てる。成功sessionメモリcache、失敗のみ明示再試行。Appの待機期限は本体処理の強制中断ではなく、本体側も独立した有限期限で終了する。BLEの要求は既存LOADだけとし、peer別の取消し権管理や新しい操作モードは追加しない。クラウド・永続cache・PDFなし。

