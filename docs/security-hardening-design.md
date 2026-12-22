# 보안 강화 설계안 (security-hardening, 목표 버전 2.0.0)

- 기준: 1.4.1 대상 자체 보안 점검 결과(F-1, F-2, N-1~N-5는 그때 붙인 항목 번호)
- 브랜치: `security-hardening` (main에서 생성)
- 범위: F-1 + N-2 (MTA2: PBKDF2 + AES-256-GCM), F-2 (대상 IP 바인딩), N-1, N-3, N-4, 기각 표 정리 2건

## 1. 요약

| 항목 | 지금 (1.4.1) | 바뀐 뒤 (2.0.0) |
|---|---|---|
| 키 유도 | `SHA256("mar-touch-v1" + 코드)` | `PBKDF2-HMAC-SHA256(코드, 고정 솔트, 600,000회, 32B)` → 방향별 키 2개 |
| 패킷 보호 | 평문 + HMAC 8바이트 | AES-256-GCM (본문 암호화, 헤더는 AAD, 태그 16바이트) |
| 프로토콜 | `MTA1` / `MTL1` | `MTA2` / `MTL2` 전용 (구버전 호환 끊음) |
| 대상 IP | UxPlay 로그 `"Remote: <ip>"` 중 마지막 값 | SETUP을 보낸 바로 그 연결의 주소 (UxPlay 최소 패치) |
| 예시 LaunchAgent 로그 | `/tmp/mac-touch-agent.log` | `~/Library/Logs/mac-touch-agent.log` |
| 재전송 방지 한도 초과 | 가장 오래된 세션 기록 삭제 | 에이전트 nonce 갱신 → 모든 수신기 재핸드셰이크 |
| Mac UDP 연결 | 오류가 날 때만 정리 | 검증 실패 시 즉시 `cancel()`, 30초 유휴 시 정리 |
| BCrypt 실패 | 0으로 채운 MAC 반환 | 실패를 호출자에게 알리고 패킷 거부 |
| `password_required` | 숨은 설정, 강제 안 됨 | 설정 키와 TXT 연동 제거, TXT `pw`는 항상 `false` |

외부 의존성 추가 없음. Windows는 `bcrypt.dll`(OS 내장), Mac은 CryptoKit + CommonCrypto(OS 내장).

## 2. F-1 + N-2: 프로토콜 MTA2

### 2.1 키 유도

```
K      = PBKDF2-HMAC-SHA256(password = 정규화한 12자 코드(ASCII),
                            salt = "mar-touch-v2/pbkdf2", iterations = 600000, dkLen = 32)
K_w2m  = HMAC-SHA256(K, "mar-touch-v2 windows->mac")   // Windows가 암호화, Mac이 복호화
K_m2w  = HMAC-SHA256(K, "mar-touch-v2 mac->windows")   // Mac이 암호화, Windows가 복호화
```

- Windows: `BCryptDeriveKeyPBKDF2`(HMAC-SHA256 핸들). Mac: CryptoKit에는 PBKDF2가 없으므로 CommonCrypto `CCKeyDerivationPBKDF(kCCPBKDF2, …, kCCPRFHmacAlgSHA256, …)`. 방향별 키는 양쪽 다 HMAC-SHA256(이미 쓰는 API).
- 600,000회는 OWASP의 PBKDF2-HMAC-SHA256 권장치. 계산은 코드가 바뀔 때 한 번(수백 ms)이며 UI 스레드가 아닌 곳에서 수행. 오프라인 대입 비용이 지금보다 약 15만 배 늘어남(59비트 × 60만 회).
- 솔트를 고정하는 이유: 코드 말고는 두 기기가 미리 공유하는 값이 없음. 코드 자체가 무작위 59비트라 사전 계산 공격의 이득이 작음.

### 2.2 방향별 키를 쓰는 이유 (GCM nonce 유일성)

GCM은 같은 키로 같은 nonce를 두 번 쓰면 인증 키가 노출됩니다. "session + seq + 방향"을 12바이트 nonce에 모두 넣으면 자리가 모자라므로(8 + 4 + 방향), **방향은 키를 나누는 것으로 보장**하고 nonce는 `id(8) || seq(4)`로 둡니다.

- Windows→Mac: `id = session`(앱 실행마다 무작위 64비트), `seq` = 모든 패킷 종류가 함께 쓰는 단일 카운터(지금도 `++seq_` 하나). seq가 2^32에 닿으면 새 session을 뽑음.
- Mac→Windows: `id = 에이전트 nonce`(에이전트 시작·재키마다 무작위), `seq` = **Mac 자신의 송신 카운터**. 지금처럼 Pong에 Ping의 session/seq를 그대로 nonce로 쓰면, 재전송된 Ping에 답할 때 같은 nonce로 다른 내용을 암호화하게 되어 위험함. 그래서 Ping의 session/seq는 암호화된 본문 안에 "되돌려 주는 값"으로 넣음.

### 2.3 패킷 형식

공통 헤더 20바이트 (평문, AAD로 인증):

```
0 magic "MTA2"   4 type   5 dir (1 = Windows->Mac, 2 = Mac->Windows)   6 reserved(2) = 0
8 id (u64: session 또는 에이전트 nonce)   16 seq (u32)
```

| 종류 | 방향 | 암호화 본문 (평문 길이) | 전체 |
|---|---|---|---|
| State | W→M | buttons, clicks, flags, 에이전트 nonce(8), x, y, scroll dx, dy(16), 대상 디스플레이(4) = 31 → 32 | 20 + 32 + 16 = 68 B |
| Key | W→M | 키 코드, 키 플래그, 에이전트 nonce(8), 눌린 키 비트맵(16) = 26 → 32 | 68 B |
| Ping / ListRequest | W→M | flags, 에이전트 nonce(8, Ping은 0), RTT(4), 대상 디스플레이(4) → 32 | 68 B |
| Pong | M→W | 되돌린 session(8), 되돌린 seq(4), flags, 선택 디스플레이(4), 크기(4), 목록 버전(4) → 32 | 68 B |
| DisplayList (`MTL2`) | M→W | 되돌린 session(8), 목록 버전(4), JSON 길이(2), JSON | 최대 1400 B 유지 |

> **구현 변경 (2026-12-09)**: 위 표의 종류별 32바이트 본문 대신, 모든 종류가 1.x 필드 배치를 그대로 쓰는 44바이트 본문 하나를 쓴다(`0 type 1 buttons 2 click 3 flags 4 session 12 agent nonce 20 seq 24 x 28 y 32 sdx 36 sdy 40 w 42 h`). 패킷은 20 + 44 + 16 = **80 B**. 본문 첫 바이트(type)와 session·seq(W→M) 또는 agent nonce(M→W)가 헤더와 같아야 받는다. Pong의 헤더 seq는 되돌린 seq가 아니라 에이전트 자신의 송신 카운터(목록 메시지와 공유)라서, 같은 Ping에 두 번 답해도 nonce가 겹치지 않는다. 목록 본문은 `0 session(8) 8 버전(4) 12 JSON 길이(2) 14 JSON`. 형식이 하나라 Windows·Mac 코드가 단순하고, UDP 한 패킷에서 12바이트 차이는 의미가 없다.

- 받는 쪽은 magic → 길이 → `dir`이 자기 쪽 수신 방향인지 → GCM 복호화(태그 검증) 순서로 확인하고, 하나라도 실패하면 버림. 복호화 전에는 어떤 필드도 쓰지 않음.
- Mac의 기존 검사(에이전트 nonce 일치, seq 증가)는 복호화된 값으로 그대로 유지. 이제 seq·session도 AAD로 인증됨.
- Windows는 Pong을 "되돌린 session·seq가 내가 보낸 Ping과 일치"할 때만 받아들임(지금과 같은 규칙, 이제 암호화된 값 기준).
- 구현: Windows `BCryptOpenAlgorithmProvider(BCRYPT_AES_ALGORITHM)` + `BCRYPT_CHAINING_MODE = BCRYPT_CHAIN_MODE_GCM`, `BCryptEncrypt/Decrypt` + `BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO`. Mac `AES.GCM.seal/open(…, authenticating: header)`.
- 골든 테스트: 고정 코드·session·seq로 만든 State/Key/Pong/DisplayList 바이트를 C++과 Swift 양쪽 테스트에 같은 값으로 넣음. 평문 키 코드가 패킷에 나타나지 않는지, 비트 하나 변조·헤더 변조·방향 뒤바꿈·nonce 재사용 시 거부되는지 확인.

### 2.4 구버전과 섞였을 때

| 조합 | 동작 | 사용자에게 보이는 것 |
|---|---|---|
| 새 Windows + 옛 Mac(1.4.x) | 옛 에이전트는 68바이트 `MTA2`를 크기 불일치로 조용히 버림. 응답 없음 | F1 > 입력 제어 상태: "응답 없음 — MacTouchAgent 2.0 업데이트가 필요하거나 페어링 코드가 다릅니다". ICMP port unreachable이면 기존처럼 "Mac 앱이 실행 중이 아님" |
| 옛 Windows + 새 Mac(2.0) | 새 에이전트는 `MTA1` 패킷을 받으면 응답하지 않고 기록만 함 | Mac 메뉴: "Windows 수신기를 2.0으로 업데이트하세요 (구버전 패킷 수신)" |

옛 에이전트를 확실히 구분하려면 Windows가 옛 방식(SHA256 키) Ping을 같이 보내야 하는데, 그러면 N-2의 약한 키가 계속 노출되므로 하지 않습니다.

## 3. F-2: 대상 IP 바인딩

### 3.1 비교

| 방안 | 내용 | 장점 | 단점 |
|---|---|---|---|
| **A. UxPlay 최소 패치 (채택)** | `raop_callbacks_t.report_client_request`에 `const char *remote_ip` 인자 하나 추가. `raop_handlers.h`의 호출부(757행 근처)에서 `utils_ipaddress_to_string(conn->remotelen, conn->remote, conn->zone_id, …)`로 만든 값을 전달 (같은 파일 910행이 이미 같은 방식으로 클라이언트 주소를 만듦). | SETUP을 보낸 연결 그 자체의 주소라 경쟁 조건이 원천적으로 없음. 바뀌는 줄이 10줄 안팎. 로그 파싱(`ParseRemoteLine`, `NoteRemote`, `last_remote_ip_`) 전부 삭제 가능 | 서드파티 코드에 손을 댐. UxPlay를 올릴 때 패치를 다시 맞춰야 함 |
| B. 패치 없이 연결 기반 조회 | `GetExtendedTcpTable`로 자기 프로세스의 TCP 7000 연결 목록을 읽어 송신기 주소를 고름 | 서드파티 무수정 | 공격자 연결도 같은 목록에 있어 어느 것이 SETUP을 보냈는지 구분할 수 없음. 경쟁 조건이 남음 |
| C. 인증으로 고르기 | 최근 접속 IP 후보 모두에 Ping을 보내고 유효한 Pong이 오는 곳을 대상으로 | 서드파티 무수정, MTA2와 잘 맞음 | 공격자가 진짜 Mac의 Pong을 중계하면 여전히 "유효한 응답"이라 경로 가로채기 자체는 막지 못함(MTA2 덕에 내용은 못 읽고 끊기만 가능) |

**채택: A.** MTA2만 적용해도 F-2의 영향은 "내용 노출"에서 "제어 끊김"으로 줄지만, 설계 문서(`mvp4-touch-design.md`)의 "현재 AirPlay 송신기 IP만" 불변식을 실제로 지키는 방법은 A뿐입니다.

### 3.2 패치 적용 방식

- 패치 파일 `third_party/patches/uxplay-client-address.patch`를 저장소에 두고, CMake 구성 단계에서 `third_party/uxplay/lib`를 `build/<preset>/uxplay-patched/lib`로 복사한 뒤 `git apply`로 적용해 그 복사본을 컴파일. 패치가 안 맞으면 구성 단계에서 바로 실패.
- 패치 대상은 `raop.h`(콜백 선언)와 `raop_handlers.h`(SETUP 처리)뿐. fp-setup(`playfair/`, `fairplay*`) 모듈은 건드리지 않음.
- 서브모듈 작업 트리와 커밋(`df67c21`)은 손대지 않음. 업스트림 갱신 시 패치만 다시 맞추면 됨.
- `CMakeLists.txt:24`의 "UxPlay sources are compiled unmodified" 주석을 "패치 1건 적용"으로 고침. GPL-3.0 조건상 패치 파일 공개는 이미 저장소에 포함되므로 문제 없음.
- 테스트: `uxplay_link_test`에 새 콜백 시그니처 확인 추가. `AdmitClient`는 이제 `(device_id, model, remote_ip)`를 받으므로 "접속 A → 접속 B(다른 IP) → A의 SETUP" 순서에서 대상이 A인지 단위 테스트로 확인.

## 4. 함께 정리하는 경량 항목

- **N-1**: `com.example.mac-touch-agent.plist`의 두 로그 경로를 `~/Library/Logs/mac-touch-agent.log`로 변경. launchd plist는 `~`를 풀지 않으므로 예시에는 `/Users/YOU/Library/Logs/mac-touch-agent.log`로 쓰고, README에 `YOU`를 바꾸라고 안내(기존 `/Users/YOU/bin`과 같은 방식). `--persist`로 시작할 때 stdout에 코드를 찍지 않고 "저장된 코드는 `--show-code`로 확인" 한 줄만 출력.
- **N-3**: `ReplayGuard.accept`가 "한도 초과"를 알려 주도록 바꾸고, `Agent`는 그때 `rekey`와 같은 경로로 에이전트 nonce를 새로 뽑고 재전송 기록을 비움. 키(페어링 코드)는 그대로라 수신기는 다음 Ping/Pong에서 자동 재핸드셰이크(1초 안팎 끊김).
- **N-4**: 복호화·검증에 실패한 패킷을 보낸 연결은 즉시 `cancel()`. 연결별 마지막 유효 패킷 시각을 기록해 30초 동안 유효 패킷이 없으면 정리(진짜 수신기는 1초마다 Ping). 연결 수 상한 64개, 넘으면 가장 오래된 것부터 정리.
- **BcryptHash**: 반환형을 `std::optional<std::array<…>>`(또는 `bool` + out 인자)로 바꾸고, 실패하면 `Encode`는 보내지 않고 `Decode`는 거부. 새 AES-GCM 경로도 같은 규칙.
- **password_required**: `Config` 필드·`config.cpp` 읽기/쓰기·TXT 연동 삭제. TXT `pw`는 상수 `false`. 기존 `config.json`에 키가 남아 있으면 무시(다음 저장 때 사라짐).

## 5. 버전

- Windows·Mac 모두 **2.0.0** (프로토콜 비호환이므로 메이저). `vcpkg.json` `version-string`, CMake 버전, `build-app.sh` `VERSION` 함께 변경.
