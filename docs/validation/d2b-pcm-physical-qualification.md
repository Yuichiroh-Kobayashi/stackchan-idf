# D2B PCM physical qualification

## 1. Purpose and authority

この文書は、Stackchan の synthetic PCM transport を物理ターゲット上で評価するための、
**current Stackchan product-specific qualification procedure** である。日付付き実行証跡、
D2B protocol specification、D2B 共通 qualification specification、firmware architecture
specification ではない。

本手順の Stackchan source authority は、各実行 generation の開始時に repository、HEAD、
tree、candidate artifact manifest として固定する。本文作成時の基準は次である。

```text
repository: Yuichiroh-Kobayashi/stackchan-idf
HEAD: 888df9b44960277a92b076ea92bb09bafe4a90dc
tree: c95cd93266948d0ed07ac77a3f815366499ddaac
```

D2B wire/protocol oracle は次の authority である。

```text
repository: Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming
commit: d572a3b2cb505be358b1ac12a697f7cba02e0865
tree: c4b93bfbf076495b376bf88170cd8ca19caa6b1b
```

特に protocol v0.1、security model、error/gap semantics、conformance matrix、
implementation guidance、および同 authority の schemas、vectors、reference decoder を
wire semantics の根拠とする。この文書はそれらを変更しない。

physical P1-B stage の host prerequisite は、使用する frozen host packageと対象pathについて、
§5で定めるcurrent authorityが成立していることである。日付付き evidence は
個別の実行結果を保存するが、この current procedure を置き換えない。逆に、この手順だけで
過去または将来の物理結果が PASS になることもない。

qualification authority のownershipは次のとおり分離する。

- D2B wire semanticsは、上記D2B protocol documents、schemas、vectorsが所有する。
- generic physical qualification invariantは、merged
  [D2B Common Physical Qualification Contract](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/main/docs/qualification/README.md)
  が所有する。
- AtomS3R、SoftAP、synthetic PCM、`/mcp/events`、P1 stage、およびStackchan固有acceptanceは
  この文書が所有する。

このownership境界をcross-reviewしたmerged common baselineは
`e79235bb66b606448891ca8ea6366f78883c4f0a`である。このcommitは本文発行時の照合基準であり、
将来のcommon authorityを永久に固定するものではない。各physical evidence generationは、その実行で
使用したD2B qualification-contract revisionをexact commitとして記録しなければならない。

## 2. Qualification scope

S3-C の対象は次である。

- synthetic PCM nominal streaming
- single-owner behavior
- negative control behavior
- normal reconnect
- abrupt reconnect
- D2B と `/mcp/events` SSE の排他
- continuous PCM stability

S3-C の対象外は次である。

- real microphone acquisition（後続 S4 の対象）
- audio quality、音響特性、聴感評価
- browser UI product qualification
- home Wi-Fi provisioning
- persistent audio recording

HTTP、WebSocket、serial、および browser/host の観測は qualification transport または evidence
であり、管理操作や永続録音を許可するものではない。

## 3. Product-specific target

現在の S3-C physical target は AtomS3R（ESP32-S3）である。qualification network は
device-hosted SoftAP を用い、HTTP port 80 上の次の endpoint を対象とする。

```text
GET /d2b/v0/
GET /d2b/v0/capabilities
GET /d2b/v0/status
WS  /d2b/v0/stream
GET /mcp/events
```

最初の4 endpoint は D2B protocol authority に従う。`/mcp/events` は Stackchan 固有の
coexistence/exclusion target であり、D2B 共通要件ではない。

COM番号、`/dev/ttyACM*` の番号、または一時的network interface名をhardware authorityに
してはならない。run-specific handoffにはstable USB/PNP identity、candidate identity、
endpoint、およびexact targetを固定する。

## 4. Synthetic PCM authority

S3-B synthetic source の negotiated parameter set は次である。

```text
sample_format: pcm-s16le-interleaved
channel_count: 1
channel_mask: 1
sample_rate: 16000 / 1
samples_per_frame: 256
maximum_binary_frame_size: 544
```

各論理sampleの期待値は次である。

```text
phase = uint16(sequence + sample_index)
sample = int16(int32(phase) - 32768)
```

最初のdata frame sequenceは`0`、以後のframeは`256`ずつ増加する。固定rateのtimestamp
cadenceはframeあたり`16000 us`である。全sampleを比較し、signed wrapを含む次の遷移を
byte interpretationとともに確認する。

```text
... 32766, 32767, -32768, -32767 ...
```

data frameは32-byte D2B envelopeと512-byte PCM payloadからなる544 bytesである。
`STREAM_START`、`STREAM_END`、sequence、timestamp、stream ID、payload length、flagsは
D2B authorityに従ってreference decoderで評価する。

## 5. Host execution-path prerequisite

generic production-path preflightはD2B common
[Production Execution-Path Preflight](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/main/docs/qualification/production-execution-path-preflight.md)
に従う。この節はその上にStackchanのqualified package/path applicabilityを追加する。

P1-B1、P1-B2、P1-B3 のphysical runは、frozen host packageと実際に使用するpathについて、
次のcurrent authorityが成立していない限り開始してはならない。

| Physical path | Current qualified host authority | Scope |
| --- | --- | --- |
| P1-B1 | `STACKCHAN_P1_HOST_EXECUTION_PATH_READY_R1` | R1 packageのproduction B1 path |
| P1-B2 | `STACKCHAN_P1_HOST_EXECUTION_PATH_READY_R1` + `STACKCHAN_P1_B2_HOST_PATH_R1_APPLICABILITY_CONFIRMED` | R1 packageのcorrected four-case B2 pathをexact-byte再検証した適用範囲 |
| P1-B3 | `STACKCHAN_P1_HOST_EXECUTION_PATH_READY_R1` | R1 packageのexact B3 evaluator path |

global markerだけを、marker取得後にmaterially変更されたpathへ自動適用してはならない。変更pathには
fresh host-only qualification、またはexact byteとbehaviorのapplicability proofが必要である。

HQ1 host qualification は次を確立する。

- evidence writerのdurabilityとgeneration collision拒否
- Windows-native serial observer fixtures
- network context変更前のoffline handoff
- production P1-B1 A–G host path
- production P1-B2 evaluatorと4-case host fixtures
- production P1-B3 exact evaluatorとpositive/negative fixtures
- failure evidence finalization
- public/private inventory、SHA256SUMS、manifest verification、read-only seal

可能な範囲でphysicalと同じruntime、runner entrypoint、child-process path、filesystem class、
evidence writer、failure finalizer、sealing logicをhost-onlyで通す。mockまたは簡略writerが
別のproduction execution pathをqualifyすることはない。

HQ1はP1-B1、P1-B2、P1-B3の**host execution pathだけ**を証明する。device behavior、
physical network behavior、physical PCM continuity、serial runtime healthの物理PASSを証明しない。

Evidence that must survive an immediately following process termination is durably flushed using a
writable authority associated with the actual write. Read-only reopenはsize/hash verificationには
使用できるが、writeのdurability authorityとはみなさない。

> Current host implementation note: qualified Windows-native writer、actual filesystem、child exit、
> primary failure、native-to-canonical import、およびfinalizerをHQ1 fixtureで実行する。
> Node APIの具体的syntaxはprotocolまたはproduct requirementではない。

## 6. Evidence generations and retry policy

generic generation lifecycle、collision、durability、retry、sealのauthorityはD2B common
[Evidence Generation and Durability](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/main/docs/qualification/evidence-generation-and-durability.md)
である。次はStackchan stageとmarkerに対する追加ruleである。

各physical claimはfresh、non-colliding evidence generationで実行する。

```text
target root absent -> create
target root exists -> STOP
```

同じgeneration内で、失敗を隠すsilent retry、期待値変更、runner修正、observer reopen、root削除後の
再実行をしてはならない。failed、incomplete、corrected、superseded generationはすべてimmutable
historical evidenceとして残す。host harness repair、observer repair、external reclassification、
physical retryはsibling fresh generationを作成する。

external reviewは原因分類を変更できるが、historical evidence bytesや当時のstage resultを変更しては
ならない。独立したP1-B1、P1-B2、P1-B3 claimはそれぞれ別generationで実行する。

## 7. Observer and epoch model

phase modelのgeneric authorityはD2B common
[Physical Session Epochs](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/main/docs/qualification/physical-session-epochs.md)
である。この節はAtomS3R observer/resetとSoftAP transitionに対するStackchan固有permission/prohibitionを
定義する。

### 7.1 PREPARATION

physical observer claim開始前に次をfreezeする。

- source HEAD/treeとcandidate artifact manifest
- runner、launcher、observer helperと各hash
- stable target identityとendpoint
- public/private/native evidence root
- exact executableとargv
- expected outputs、success/failure markers、retry policy

### 7.2 SETUP_EPOCH

predeclaredされた場合に限り、次を含められる。

- serial observer start
- observer openに伴うUSB reset
- same-device re-enumerationとobserver recovery
- candidate-ready確認
- SoftAP activation
- Windows client association

同一stable PNP identityのre-enumerationであることを再確認する。異なるdeviceへのfallbackは禁止する。
setup epoch中の許容eventはrun-specific handoffで明示する。

### 7.3 QUALIFICATION_EPOCH

normal B-stageでは、明示的なtested conditionでない限り次を0とする。

```text
reset
reboot
serial reopen
USB detach/attach
port transition
observer resume/re-enumeration
runner retry
network-context restart
```

observer lossやresetはPASSへ正規化せず、適切なfailure/HOLDとしてgenerationを停止する。

### 7.4 FINALIZATION

宣言済みのclaim-bearing recoveryまたはsame-generation cleanupがある場合は、それを完了して証拠を
確定してからobserver/writerのfinal evidenceを記録する。続いてepoch end offsetを固定し、observerと
writerを停止する。その後にinventory、SHA256SUMS、manifest verification、manifest自身のSHA-256、
read-only sealの順でfinalizeする。

## 8. Serial observer contract

generic observer session、health dimension、absence authorityはD2B common
[Host Observer Contract](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/main/docs/qualification/host-observer-contract.md)
に従う。次はStackchan serial observerに必要なstable identityとstream dimensionである。

Stackchan observer sessionは少なくとも次を持つ。

```text
one helper process identity
stable hardware identity
one raw evidence stream
one decoded evidence stream
one liveness stream
one byte-progress stream
one final summary
```

`process liveness != byte progress`である。processが生存していること、portが列挙されること、または
networkが到達可能なことだけではserial evidence healthを証明しない。

serial livenessまたはbyte-progressのtimeoutは`OBSERVER_HEALTH_WATCHDOG`であり、D2B wire timingや
product response deadlineではない。

setup re-enumerationをまたいで一つのserial handleが存続する必要はない。同じstable hardwareを
再同定し、observer session、port epoch、unhealthy interval、resumeを明示できればsetup observer
sessionとして扱える。qualification epochはより厳しく、port transition、capture resume、resetを
FAILとする。

negative absence claimには、対象case window全体で関連observerがhealthyだった証拠が必要である。
単にbreadcrumbを見なかっただけではPASSにならない。caseごとにliveness、byte progress、decoded
breadcrumbのどれを必要とするかをfreezeする。

## 9. SoftAP and offline handoff

runの順序は次とする。

```text
host qualification package freeze
-> serial observer setup
-> candidate ready
-> exact commands and authorities materialized
-> SoftAP activation/association
-> execute frozen local commands
```

network-context transition後にqualification-critical command、path、target、expectationを新規構築しては
ならない。run-specific evidenceとして、概念上次をassociation前に完成させる。

```text
P1_BX_OFFLINE_HANDOFF.md
P1_BX_EXACT_COMMANDS.txt
```

これらは固定credential文書ではない。target IP、candidate、runner/launcher/observer identity、exact
argv、evidence roots、expected outputs、failure markersだけを持つrun-specific materializationである。
SoftAP SSID/PSKその他credentialはpublic evidenceへ保存しない。home Wi-Fi provisioningは実施しない。

## 10. P1-A nominal qualification

現在のaccepted physical authorityは次である。

```text
STACKCHAN_S3C_P1A_R3_NOMINAL_D2B_PHYSICAL_PASS
```

current procedureでは新しいgenerationごとに、次のnominal contractを独立して確認する。

1. `GET /d2b/v0/`のprotocol/version identity
2. capabilities reference validationとSection 4のexact profile
3. initial Public Status R1: idle、owner 0、queue 0、drop counters 0、`no-store`
4. one WebSocket、`hello -> welcome -> READY`
5. READYで`ping -> pong`
6. `start_stream -> stream_started -> binary`の順序
7. 320 PCM data frames以上、81920 logical samples以上
8. exact envelope、sequence、timestamp、全synthetic sampleとsigned wrap
9. cause/drop flags 0、sequence gaps 0、timestamp mismatch 0
10. streaming Public Status: streaming、owner 1、queue `0..1024`かつ256の倍数、drops 0、uptime増加
11. orderly stop: final PCM、`STREAM_END`、`stream_stopped`
12. stop後READY recoveryの`ping -> pong`
13. peer Close classificationとfinal idle session release
14. qualification epochのreset、fatal signature、observer failure 0

`STREAM_END`はpayload-freeで、next logical sequenceを持ち、`stream_stopped`より先に観測する。

clientはnormal closeとしてcode 1000を要求できる。peer Closeのaccepted observationは次のいずれかである。

```text
1000 -> normal close with status
1005 + empty reason -> normal close without status
```

1005は「status codeを含まないClose frameを受信した」ことを表すapplication-local sentinelであり、wireへ
送信してはならない。D2BやESP-IDFが1000 echoを必須とする、とは判定しない。1006や予期しないcodeは
normal completionとして扱わない。close後はbounded pollingでidle、owner 0、queue 0、drops 0を確認する。

## 11. P1-B1 ownership and negative lifecycle

case classとgeneric lifecycle/absence invariantはD2B common
[WebSocket Lifecycle Qualification](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/main/docs/qualification/websocket-lifecycle-qualification.md)
に従う。この節はStackchan P1-B1 A-Gのexact errors、ownership、stream ID、sequence acceptanceを追加する。

P1-B1 physicalは現在pendingであり、HQ1 host fixture PASSからphysical PASSへ昇格してはならない。
caseを次の4classへ分離する。

```text
HANDSHAKE_NEGATIVE
SESSION_CONTROL_NEGATIVE
LIFECYCLE_POSITIVE
ABRUPT_LIFECYCLE
```

各caseはinitial/final idle gateを持つ。前caseのownershipが解放されなければreset等で消さず、
`STALE_SESSION_LIFECYCLE_FAILURE`として停止する。

### 11.1 A — HANDSHAKE_NEGATIVE: second WebSocket

Connection AをREADY ownerとして保持し、Connection Bのadmissionを試みる。hard semanticは次である。

```text
B is not admitted
B welcome count = 0
B control/binary data count = 0
A is not displaced
A ping/pong remains responsive
public status retains exactly A
```

B側のclient runtimeに`error`、`close`、close code、terminal eventが一定時間内に現れるかはdiagnostic only
である。absence verdictにはcontender observationとfixture/device observer healthが必要である。現行
Stackchan implementationではdevice-side pre-handshake rejection breadcrumbをcorroborationに使用できるが、
そのliteral log stringをD2B protocol requirementへ昇格しない。

### 11.2 B — SESSION_CONTROL_NEGATIVE: invalid state

STREAMING中に2回目の`start_stream`を送信する。

```text
error.code = invalid_state
replacement stream_started = 0
session cleanup
final idle
```

error後にconnectionを保持することは現行thin adapterの必須条件ではない。

### 11.3 C — SESSION_CONTROL_NEGATIVE: authentication rejection

isolated synthetic deploymentへnon-secret test canaryを含む`pairing-token` authentication objectを送る。

```text
error.code = unauthorized
welcome count = 0
binary count = 0
session cleanup
server-side canary leakage = 0
```

これは現行Stackchan deployment behaviorである。D2B v0.1はpairing-tokenをOptional/Recommendedとして
許しており、すべてのD2B implementationがauthenticationを拒否するという意味ではない。token、
authentication object、raw audioはserver logやpublic statusへ出してはならない。

### 11.4 D — SESSION_CONTROL_NEGATIVE: binary client control

READY clientから小さいbinary messageを送る。

```text
error.code = invalid_message
stream_started = 0
session cleanup
final idle
```

### 11.5 E — SESSION_CONTROL_NEGATIVE: control size

送信直前にUTF-8 encoded lengthが正確に2049 bytesであることを機械確認する。

```text
error.code = frame_too_large
session cleanup
final idle
```

### 11.6 F — LIFECYCLE_POSITIVE: normal reconnect

Session Nをorderly stop/normal closeし、final idle後にSession N+1を開始する。

```text
both stream_id > 0
stream_id_N+1 != stream_id_N
both first sequence = 0
both first frame STREAM_START = 1
no stale old-session control/data
both final idle
```

### 11.7 G — ABRUPT_LIFECYCLE

admitted clientを、WebSocket Closeを要求せずにprocess exit等で消失させる。USB detach、device reset、
SoftAP restartをabrupt client eventの代用にしてはならない。

```text
old owner cleanup
no stale ownership
new connection admitted
new nonzero stream_id different from old
first sequence = 0
STREAM_START = 1
no stale old-session events
final idle
```

lost connectionについてorderly `STREAM_END`や`stream_stopped`をfabricateして要求しない。

## 12. P1-B2 D2B / SSE exclusion

P1-B2 physicalは現在pendingである。current Stackchan implementationは、競合serviceを常に維持する
generic coexistence policyではなく、SSEからD2Bへintentional handoffするstate machineを持つ。次の4caseを
独立にphysical評価する。

### 12.1 B2-A — D2B_ACTIVE_BLOCKS_SSE

```text
D2B READY owner active
-> /mcp/events admission rejected with HTTP 409
-> no SSE worker admitted
-> D2B owner retained
-> D2B ping/pong remains valid
```

その後D2Bをnormal releaseする。

### 12.2 B2-B — D2B_RELEASE_RESTORES_SSE

```text
D2B normal release
-> /mcp/events admission succeeds
-> valid SSE HTTP response
-> real SSE prelude or another allowed SSE frame observed
-> no stale D2B exclusion debt
```

### 12.3 B2-C — SSE_TO_D2B_HANDOFF

SSE workerがactiveであることを確認してからD2B handshake #1を試みる。

```text
D2B attempt #1 does not reach OPEN
welcome = 0
D2B data = 0
D2B owner acquisition = 0

SSE subscriber is intentionally invalidated
private zero-length wake is not exposed as application SSE data
SSE asynchronous request completes
exclusion returns to idle
```

最初のrejected D2B attemptはhandoff mechanismの一部であり、SSEがactiveのまま維持されることを示す
evidenceではない。宣言されたhandoffに従うintentional SSE terminationはfailureではない。

### 12.4 B2-D — POST_SSE_HANDOFF_D2B_RETRY

B2-Cのworker completion後だけD2B handshake #2を実行する。

```text
OPEN
hello/welcome
READY
ping/pong
normal D2B close/release
no persistent exclusion/inhibition debt
```

current host fixtureで事前にfreezeされている場合は、D2B release後のfresh SSE admission recoveryを追加で
観測してよい。ただしhost-only repair中に追加されていないproofをphysical blockerへ昇格しない。

HQ1-E-R1はこの4caseを実行するcorrected host fixture/evaluator pathだけを証明する。AtomS3R上の排他、
worker lifecycle、owner debt、private wake behaviorはphysical NOT RUNであり、P1-B2 generationで証明する。

## 13. P1-B3 exact continuous PCM stability

P1-B3 physicalは現在pendingである。continuous acceptance authorityは次である。

```text
PCM data frames: 3750
logical samples: 960000
logical duration: 60.000 seconds
```

この`60.000` logical secondsと3750 framesは`OBSERVATION_OR_LOGICAL_DURATION`である。

全accepted frameについて、544-byte envelope/payload、stream ID、sequence、timestamp、256 PCM samples、
flagsをreference decoderで検証する。最低条件ではなく、最初の3750 accepted framesの全sampleを
評価する。

次を0とする。

```text
missing sequence
duplicate/regressed sequence
timestamp regression
timestamp cadence mismatch
sample mismatch
producer drop
output queue drop
unexpected discontinuity/cause/drop flags
decoder error
```

signed wrapを全てexactに評価する。3750 frames未満はFAILである。wall-clock timeoutは
`HOST_ORCHESTRATION_ESCAPE`としてhung harnessから脱出するためだけに使い、product timing requirementや
60秒以内のwall completion要求にはしない。

## 14. P1-B3 periodic Public Status

physical runnerは実行前にstatus observation pointsをfreezeする。現在の推奨点は次である。

```text
before stream
after STREAM_START
approximately 10 logical seconds
approximately 20 logical seconds
approximately 30 logical seconds
approximately 40 logical seconds
approximately 50 logical seconds
near 60 logical seconds
after orderly stop
```

各streaming snapshotはPublic Status R1をvalidateし、次を要求する。

- state `streaming`、connected owner continuity 1
- producer/output drop counters 0
- queue gaugeがcurrent product bound `0..1024`内かつ256-sample単位
- uptime strictly increasing
- WebSocket reconnectなし

final snapshotはidle、owner 0、queue 0、drops 0とする。HTTP status polling自体がsequence gap、timestamp
mismatch、drop、reconnectを生じさせてはならない。

## 15. Failure classifications

次はStackchan qualification result classであり、D2B protocol error codeではない。

| Classification | Meaning |
| --- | --- |
| `HOST_OBSERVER_FAILURE` | observer identity、continuity、health、finalizationの失敗 |
| `HOST_HARNESS_FAILURE` | runner、launcher、writer、classifier、fixture、command pathの失敗 |
| `NETWORK_FAILURE` | frozen targetへのqualification transportが成立しない |
| `SECOND_WS_OWNERSHIP_FAILURE` | contenderがadmitされる、またはownerがdisplaceされる |
| `CONTROL_ERROR_CONTRACT_FAILURE` | expected control error/order/cleanupが成立しない |
| `AUTHENTICATION_REJECTION_FAILURE` | current Stackchan rejection behaviorが成立しない |
| `AUTHENTICATION_LOG_LEAK_FAILURE` | test canaryまたはcredential相当がserver evidenceへ漏れる |
| `NORMAL_RECONNECT_IDENTITY_FAILURE` | new stream/session identityまたはsequence resetが成立しない |
| `ABRUPT_RECONNECT_FAILURE` | abrupt owner cleanup、new admission、stale-event gateの失敗 |
| `STALE_SESSION_LIFECYCLE_FAILURE` | case後にowner/queue debtが残る |
| `SSE_EXCLUSION_FAILURE` | D2B/SSE exclusion、宣言されたdirectional transition、worker completion、exclusion debt cleanup、stable-state recovery、またはlater-admission recoveryの失敗 |
| `PCM_STABILITY_FAILURE` | exact frame/sample/continuity/drop acceptanceの失敗 |
| `DEVICE_RUNTIME_FAILURE` | qualification epoch中のpanic、reset、watchdog等のdevice failure |
| `OPERATOR_INTERRUPTION` | predeclared手順外のoperator interruption |

host observer/harness failureは自動的にfirmware、device、network、protocol defectを意味しない。反対に、
host failure後に未実行となったphysical caseをPASSとして扱ってはならない。各generationは一つのprimary
classificationと、必要なdiagnostic findingを保存する。

## 16. Evidence package contract

generic publication、durability、finalization、sealはD2B common
[Evidence Generation and Durability](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/main/docs/qualification/evidence-generation-and-durability.md)
に従う。次はStackchan generationが追加で保持するinventoryである。

run-specific evidenceは少なくとも次を含む。

- source、tree、candidate artifact、D2B authority
- runner、launcher、observer、runtime、target identity
- preparation/setup/qualification/finalization epoch boundaries
- exact argvとinvocation count
- per-case resultとclassification
- Public Status evidence
- qualification-epoch serial sliceとsanitized review
- observer liveness、byte progress、final summary
- public/private separationとcredential redaction
- mutation ledger
- final source/artifact/runtime authority
- relative-path `SHA256SUMS`
- `SHA256SUMS`自身のSHA-256

raw serial、credential、sensitive network/PNP detailはprivate policyに従う。raw PCM payload dumpは後続の
明示policyが要求しない限りpublic evidenceへ置かない。全substantive writer停止後にmanifestを生成し、
authority rootから全entryをverifyしてからgenerationをread-onlyにsealする。

## 17. Claim boundaries and success markers

host fixture PASSとphysical PASSを明確に分離する。

| Stage | Claim | Current status at this procedure revision |
| --- | --- | --- |
| HQ1 | frozen host execution path | PASS |
| P1-A | nominal AtomS3R D2B/PCM physical behavior | physical PASS |
| P1-B1 | ownership/negative/reconnect lifecycle | physical pending |
| P1-B2 | D2B/SSE exclusion | physical pending |
| P1-B3 | exact 60-logical-second stability | physical pending |
| S3-C final | all mandatory S3-C physical claims | NOT established |

current run/report conventionのmarkerは、一つのsealed evidence generationのsummaryである。markerはD2B
protocol stateを変更せず、前stageのPASSを後stageへ昇格しない。historical failed generationもPASSへ
書き換えない。

## 18. S3-C closure

S3-Cは、独立したphysical authorityが次のすべてに存在する場合だけcloseできる。

```text
P1-A physical PASS
P1-B1 physical PASS
P1-B2 physical PASS
P1-B3 physical PASS
```

さらにcandidate artifact/source authorityが各stageを通して有効で、mandatory device-runtime、observer、
evidence finalization gatesがPASSしていなければならない。HQ1だけではS3-Cをcloseできない。

## D2B common qualification integration

observer health、evidence generation、epoch、absence authority、WebSocket lifecycle、production-path preflight、
offline handoff、durability/finalizationのgeneric invariantは、merged D2B common qualification contractを
参照し、この文書へ複製しない。AtomS3R、SoftAP gesture、synthetic PCM parameters、SSE endpoint、
P1 stage名、specific serial breadcrumb、failure class、success markerはStackchan固有事項として本文側に残す。

競合時にexisting serviceをpreserveするか、terminateしてhandoffするかはproduct-specific policyであり、
D2B common qualificationが一方を一般要件として固定してはならない。
