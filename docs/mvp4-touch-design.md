# MVP 4 — 터치·펜 역제어 (LG gram 2in1 → M1 MacBook Air)

작성: 2026-12-07. 기준점: 태그 `v1.0-airplay-only`, 브랜치 `mvp4-touch-control`.

## 1. 구조

```
[Windows 영상 창] WM_POINTER* (터치 / 펜, 펜 호버 포함)
   → 레터박스 제외 영상 영역 기준 정규화 (0..1, 0..1)
   → GestureEngine (탭·더블탭·드래그·길게 누르기·두 손가락 스크롤·펜)
   → TouchSender: UDP 상태 패킷 + HMAC-SHA256, 현재 AirPlay 송신기 IP만
   → [Mac] mac-touch-agent: 서명·시퀀스 검증 → CGEvent (이동·클릭·드래그·스크롤)
   ← Pong (에이전트 nonce, Mac 디스플레이 크기) → F1 패널 상태 "연결됨 · 3 ms · 1470x956"
```

원칙
- 제스처 판정은 Windows 쪽에서 끝낸다. Mac 에이전트는 "커서 위치 + 버튼 상태 + 스크롤량"을 그대로 실행한다.
- 기능이 꺼져 있으면(`touch_control: false`, 기본값) WM_POINTER를 건드리지 않는다. 기존 AirPlay 앱과 동작이 같다.
- F1 패널이 열려 있으면 터치·펜은 패널 조작에 쓰이고 Mac으로 보내지 않는다.
- UxPlay 원본은 수정하지 않는다.

## 2. Windows 송신부 (`src/input/`)

| 파일 | 역할 |
|---|---|
| `touch_protocol.*` | 패킷 인코딩/디코딩, 페어링 코드 정규화, 키 유도, HMAC (BCrypt) |
| `gesture_engine.*` | 플랫폼 독립 제스처 상태 기계 (단위 테스트 대상) |
| `touch_sender.*` | 듀얼스택 UDP 소켓, Ping/Pong, 상태, 송신 대상 주소 해석 |
| `video_geometry.h` | 렌더러와 같은 레터박스 계산 + 정규화. 영상 안에서 Mac 화면 비율(Pong의 point 크기)이 1% 넘게 다르면 macOS가 넣은 검은 띠도 뺀다(`FitAspect`) |

### 2.1 포인터 입력
- `WM_POINTERDOWN/UPDATE/UP/CAPTURECHANGED`, `GetPointerType`, `GetPointerTouchInfo` / `GetPointerPenInfo`.
- 펜 호버 = `POINTER_FLAG_INCONTACT` 없는 UPDATE. 사이드 버튼 = `PEN_FLAG_BARREL`.
- 기능이 켜져 있으면 `SetWindowFeedbackSetting`으로 터치·펜 시각 피드백과 길게 누르기 우클릭을 끄고, `WM_TABLET_QUERYSYSTEMGESTURESTATUS`에 press-and-hold 비활성 응답을 준다.
- 처리한 포인터 메시지는 0을 반환해 마우스 메시지로 승격되지 않게 한다.

### 2.2 좌표
- 렌더러와 같은 식: `scale = min(client_w / video_w, client_h / video_h)`, 가운데 정렬.
- 영상 영역 밖에서 시작한 접촉은 무시한다. 영역 안에서 시작한 드래그가 밖으로 나가면 0..1로 잘라서 보낸다.

### 2.3 제스처 (1차)
| 입력 | Mac 동작 |
|---|---|
| 손가락 탭 (500 ms 미만, 8 px 이내) | 좌클릭 |
| 300 ms 안에 20 px 이내 재탭 | 더블클릭 (click state 2, 3) |
| 누른 채 8 px 넘게 이동 | 좌드래그 (누른 지점에서 시작) |
| 500 ms 정지 | 우클릭 |
| 두 손가락 | 스크롤 (손가락 이동 방향대로 내용 이동) |
| 펜 호버 | 커서 이동 |
| 펜 끝 | 즉시 좌버튼 누름 → 드래그 → 뗌 (더블탭 규칙 동일) |
| 사이드 버튼 + 펜 끝 | 우클릭 / 우드래그 |

2차: 핀치 줌, 세 손가락 스와이프, 키보드, 지우개.

### 2.4 송신 대상
- UxPlay는 연결마다 `Remote: <ip>`를 INFO로 로그한다. 우리 로그 콜백이 이를 읽어 두고, 연결이 승인될 때 그 주소를 송신기 IP로 확정한다. 이 기능 때문에 UxPlay 내부 로그 레벨은 항상 INFO 이상으로 두고, 사용자 설정(`protocol_log_level`)은 우리 콜백에서 거른다.
- 형식: IPv4 `192.168.0.2`, IPv6 링크 로컬 `fe80::xxxx:xxxx:xxxx:xxxx%<zone>`, 일반 IPv6. `getaddrinfo(AI_NUMERICHOST)`로 `sockaddr_in6`(scope id 포함)를 얻고, IPv4는 `::ffff:a.b.c.d`로 매핑해 듀얼스택 소켓 하나로 보낸다.
- 연결이 끝나면 대상이 지워지고 송신을 멈춘다.

### 2.5 F1 패널 "터치/펜" 탭
- 토글 "터치/펜 역제어", 페어링 코드 입력, 포트(기본 47800), 상태: 꺼짐 / 미러링 연결 없음 / 페어링 코드 없음 / 에이전트 응답 없음 / 연결됨(지연, Mac 디스플레이 크기).
- 설정: `touch_control`(false), `touch_port`(47800), `touch_token`(""), `touch_display_id`(0 = 자동), `touch_display_name`("").
- "터치 대상" 드롭다운: "자동 (AirPlay 화면 우선) → 현재 해당 화면 이름"과 Mac의 모든 디스플레이("이름 — W×H pt (PW×PH px) · 내장/메인/미러링"). 목록 버전이 바뀌면 자동으로 갱신한다.

## 3. 프로토콜 (UDP, 리틀 엔디언, 56바이트 고정)

| 오프셋 | 크기 | 필드 |
|---|---|---|
| 0 | 4 | magic `"MTA1"` |
| 4 | 1 | type: 1 State, 2 Ping, 3 Pong, 4 ListRequest |
| 5 | 1 | buttons: bit0 좌, bit1 우 |
| 6 | 1 | click_count (현재 누름의 1..3) |
| 7 | 1 | flags: bit0 커서 위치 유효, bit1 대상=MacBook 내장 화면(구버전 수신기의 State·Ping, 대상 ID 0일 때), bit2 대상 선택·디스플레이 목록 지원(Pong) |
| 8 | 8 | session: Windows 앱 실행마다 무작위 u64 |
| 16 | 8 | agent_nonce: Pong은 에이전트 nonce, State는 받은 nonce 그대로, Ping은 0 |
| 24 | 4 | seq (u32, session 안에서 단조 증가) |
| 28 | 4 | x (f32, 0..1). Pong: 디스플레이 목록 버전(u32 비트) |
| 32 | 4 | y (f32, 0..1). Pong: 실제로 고른 CGDirectDisplayID(u32 비트) |
| 36 | 4 | scroll_dx (f32, 영상 폭 기준 정규화, 이 패킷에서만 유효) |
| 40 | 4 | scroll_dy (f32) |
| 44 | 2 | Pong: 고른 디스플레이 폭(point). State·Ping·ListRequest: 대상 CGDirectDisplayID 하위 16비트(0 = 자동) |
| 46 | 2 | Pong: 고른 디스플레이 높이(point). State·Ping·ListRequest: 대상 ID 상위 16비트 |
| 48 | 8 | HMAC-SHA256(key, bytes[0..48)) 앞 8바이트 |

- 키: `SHA256("mar-touch-v1" + 정규화한 페어링 코드)`. 정규화는 대문자로 바꾸고 `-`와 공백을 뺀다.
- 페어링 코드: 에이전트가 생성한다. 혼동되는 글자를 뺀 31자 알파벳으로 12자, `XXXX-XXXX-XXXX` 형식(약 59비트).
- 재전송 방지: State는 현재 에이전트 nonce와 일치해야 하고, session마다 마지막 seq보다 커야 한다(최근 session 16개 기억). 에이전트를 재시작하면 nonce가 바뀌므로 이전 패킷은 무효가 된다. Ping은 Pong만 돌려주므로 재전송돼도 해가 없다.
- 유실 대응: State는 전체 상태를 담는다. 접촉 중에는 100 ms마다 다시 보낸다. 에이전트는 버튼이 눌린 상태에서 500 ms 동안 State가 없으면 버튼을 놓는다. 스크롤량은 해당 패킷에서만 적용된다.
- Ping 주기는 1초다. 3초 동안 Pong이 없으면 "응답 없음"으로 표시한다.
- 터치 대상(F1 > 터치 / 펜 > 터치 대상, `config.json`의 `touch_display_id`(0 = 자동)와 `touch_display_name`):
  - Windows는 State·Ping의 44..47에 대상 CGDirectDisplayID를 담는다. 0이면 에이전트가 고른다.
  - "자동 (AirPlay 화면 우선)"은 Windows가 목록에서 이름이 수신기 이름(`device_name`)과 같은(대소문자 무시, 다음으로 포함) 디스플레이, 그다음 이름에 "AirPlay"가 들어간 내장 아닌 디스플레이의 ID를 보낸다. HDMI 모니터보다 AirPlay 화면이 먼저다. 없으면 0.
  - 에이전트(`--display auto`, 기본)는 `TouchCore.DisplaySelection.choose(target:mode:among:)`로 고른다. 대상 ID가 연결돼 있으면 그 화면, 아니면 자동(확장 화면 중 "AirPlay" 이름 우선, 없으면 내장 화면). bit1(구버전 수신기)은 자동 대신 내장 화면.
  - Pong은 고른 ID, 그 point 크기, 디스플레이 목록 버전, bit2를 돌려준다. Windows는 같은 대상에 대한 Pong의 크기만 비율 보정(FitAspect)에 쓴다. 선택이 바뀌면 곧바로 Ping을 보낸다.
  - 목록 버전이 Windows가 가진 것과 다르면 Windows는 ListRequest(현재 agent nonce를 담아야 함)를 보내고, 에이전트는 디스플레이 목록 메시지로 답한다. 목록이 바뀌어 고른 ID가 사라지면 같은 이름의 화면(ID가 바뀐 경우)을 쓰고, 그것도 없으면 자동으로 대체하며 F1에 "(연결 안 됨)"을 표시한다.
  - bit2가 없는 구버전 에이전트는 자기 디스플레이 크기를 그대로 쓰고, 상태에 "구버전"으로 표시한다.
- 디스플레이 목록 메시지(Mac → Windows, ListRequest의 응답, 최대 1400바이트):

  | 오프셋 | 크기 | 필드 |
  |---|---|---|
  | 0 | 4 | magic `"MTL1"` |
  | 4 | 8 | session |
  | 12 | 8 | agent nonce |
  | 20 | 4 | 목록 버전 (u32) |
  | 24 | 2 | JSON 길이 n (u16) |
  | 26 | n | JSON(UTF-8): `{"displays":[{"builtin":true,"h":956,"id":1,"main":true,"mirrors":0,"name":"Built-in Retina Display","ph":1912,"pw":2940,"w":1470}, …]}` |
  | 26+n | 8 | HMAC-SHA256(key, bytes[0..26+n)) 앞 8바이트 |

  - 양쪽 모두 키를 정렬한 압축 JSON을 쓴다(nlohmann `dump()`와 같은 이스케이프). 골든 목록 테스트로 바이트가 같음을 확인한다.
  - 1400바이트를 넘으면 에이전트가 이름을 40자로 줄이고, 그래도 넘으면 뒤쪽 디스플레이를 뺀다.
  - 에이전트는 `CGDisplayRegisterReconfigurationCallback`(메인 런 루프, 300 ms 뒤 한 번 갱신)과 2초 주기 확인으로 목록을 새로 읽고, 내용이 바뀌면 버전을 올린다. 메인 스레드는 `RunLoop.main.run()`으로 돈다(`dispatchMain()`은 NSScreen 갱신과 콜백을 받지 못한다).
- 에이전트는 사설·링크 로컬·루프백 주소(IPv4 10/8, 172.16/12, 192.168/16, 169.254/16, 127/8, IPv6 fe80::/10, fc00::/7, ::1)에서 온 패킷만 받는다. 서명이 틀린 패킷은 응답 없이 버린다.

## 4. Mac 에이전트 (`mac-touch-agent/`)

- Swift Package. 라이브러리 `TouchCore`(프로토콜·페어링, 테스트 대상)와 실행 파일 `mac-touch-agent`로 나뉜다. 외부 의존성 0: Network, CryptoKit, CoreGraphics, ApplicationServices.
- 빌드: `swift build -c release`, 테스트: `swift test`. macOS 12 이상.
- 옵션:
  - `--port 47800`
  - `--display auto|main|<id>`: 대상 디스플레이(기본 `auto` = 수신기 선택을 따름)
  - `--list-displays`: ID, 이름, 위치, point·pixel 해상도, 메인·내장·미러 여부
  - `--persist`, `--rotate-token`(= `--new-code`), `--forget-token`, `--show-code`: 아래 페어링 참고
  - `--invert-scroll`
  - `--verbose`
- 페어링 코드:
  - 기본: 실행마다 `Pairing.generate()`로 새 1회용 코드를 만든다. 메모리에만 두고 디스크에 쓰지 않는다.
  - `--persist`: `~/Library/Application Support/mac-touch-agent/pairing-code`(폴더 0700, 파일 0600, 원자적 교체)에 저장한 코드를 쓰고, 없으면 만들어 저장한다.
  - `--rotate-token`: 저장된 코드를 즉시 새 코드로 바꾼 뒤 `--persist`처럼 동작한다.
  - `--forget-token`: 저장 파일을 지우고 끝낸다. 1회용 모드에서 저장 파일이 남아 있으면 시작할 때 안내한다.
- 권한:
  - 시작할 때 `AXIsProcessTrustedWithOptions(prompt)`로 손쉬운 사용 권한을 확인하고, 없으면 안내 후 대기한다(권한 허용 후 재실행).
  - macOS 15 이상에서는 로컬 네트워크 권한 창이 뜰 수 있다. 터미널에서 실행하면 권한은 터미널 앱에 부여된다.
- 좌표 변환: `CGDisplayBounds(display)`(point, 전역 좌표) 원점 + (x·w, y·h).
- 이벤트: `mouseMoved` / `left|rightMouseDown|Dragged|Up`(click state 설정), `scrollWheelEvent2`(pixel, continuous). 모든 이벤트는 `.cghidEventTap`으로 보낸다.
- LaunchAgent 예시 plist를 함께 둔다(로그인 시 자동 실행).

## 5. 테스트

Windows `touch_test`:
- HMAC-SHA256 RFC 4231 테스트 벡터
- 패킷 왕복, 변조·키 불일치 거부
- 정규화와 레터박스
- 제스처 시나리오: 탭, 더블탭, 드래그, 길게 누르기, 두 손가락 스크롤, 펜 호버·사이드 버튼
- 주소 해석: IPv4, `fe80::…%zone`, 일반 IPv6
- 루프백(127.0.0.1, ::1) 가짜 에이전트와 Ping/Pong·State 왕복
- Swift 테스트와 공유하는 골든 패킷

Mac `swift test`: 같은 HMAC 벡터·골든 패킷 검증, 재전송 거부, 페어링 코드 정규화.

실기기 테스트 순서는 `mac-touch-agent/README.md`에 정리한다.
