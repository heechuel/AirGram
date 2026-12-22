# MVP 4 2차-1단계 — UI 완성 (Mac 메뉴바 앱 + Windows 대기/홈 화면)

작성: 2026-12-08, 버전 1.2.0. 기준점: 태그 `v1.1-touch-control`(1.1.0), 브랜치 `mvp4-phase2-ui`.

목표
- Mac: 터미널 없이 메뉴바에 상주하는 `MacTouchAgent.app`. 기존 `TouchCore`와 와이어 프로토콜은 그대로 쓴다.
- Windows: 미러링 전의 빈 화면 대신 다크 테마 대기/홈 화면. 영상이 들어오면 자동으로 사라지고, 미러링 중 D3D11VA zero-copy 경로에는 영향이 없다.
- 두 쪽 모두 외부 의존성을 추가하지 않는다 (Mac: AppKit, Windows: 기존 Dear ImGui + 맑은 고딕).

## 1. 현재 구조에서 확인한 사실 (설계의 근거)

| 위치 | 사실 | 설계에 주는 영향 |
|---|---|---|
| `mac-touch-agent/Package.swift` | 타깃은 `TouchCore`(라이브러리), `mac-touch-agent`(실행 파일), 테스트 3개 | |
| `Sources/mac-touch-agent/Agent.swift` | `Agent`의 `key`·`nonce`가 `init`에서 고정된다. 리스너 실패 시 `exit(1)` | 코드 재발급에는 키·nonce 교체 API가, 앱에는 `exit` 대신 오류 상태 보고가 필요 |
| `Agent.swift`, `Injector.swift`, `Displays.swift` | UDP 처리·CGEvent 주입·디스플레이 목록이 **실행 파일 타깃** 안에 있다 | 앱과 CLI가 함께 쓰려면 라이브러리 타깃으로 옮겨야 한다 (`TouchCore`는 변경 없음) |
| `main.swift` | `ensureAccessibility()`가 권한이 생길 때까지 `Thread.sleep`으로 막는다 | 앱은 막지 않고 주기적으로 확인해 메뉴에 상태를 표시 |
| 프로토콜 | 지연(RTT)은 Windows만 잰다(Ping→Pong). Mac은 RTT를 알 수 없다 | Mac 메뉴의 "지연" 표시를 위해 작은 프로토콜 확장 필요 (4.1) |
| `src/video/video_renderer.cpp` `ClearAndPresentIdle()` | 영상이 없을 때 `(0.08, 0.08, 0.10)`으로 지우고, 오버레이가 보일 때만 그린다 | 대기 화면은 이 경로에만 그리면 영상 경로와 분리된다 |
| `video_renderer.cpp` 렌더 루프 | 오버레이가 안 보이면 영상 없이 다시 그리지 않는다. HUD만 있으면 4 Hz, 패널이 열리면 약 60 Hz | 대기 화면은 4 Hz + 입력 시 즉시 다시 그리기로 충분 |
| `stats_.streaming` | **패킷 도착** 시 `true`, `OnVideoStop`에서 `false` | "영상이 실제로 보이는가"의 기준으로는 부족 → 첫 프레임 present 기준 플래그를 새로 둔다 |
| `src/app/main.cpp` `TouchActive()` | 터치 역제어가 켜져 있고 F1 패널이 닫혀 있으면 WM_POINTER를 가로채 0을 돌려준다 | 그대로 두면 대기 화면 버튼을 터치로 못 누른다 → 영상이 없을 때는 가로채지 않음 |
| `Readvertise()` | 광고할 인터페이스 목록(`kind`, `ipv4_text`, `description`)을 고르지만 UI에는 넘기지 않는다 | `HudInfo`에 광고 중인 인터페이스 목록을 추가 |
| `HudInfo`, `UiAction` | 상태 전달과 패널 동작 전달 통로가 이미 있다 (`Readvertise`, `Disconnect` 등) | 새 화면도 같은 통로를 쓴다 |

## 2. Mac 메뉴바 앱 (`MacTouchAgent.app`)

### 2.1 패키지 구조

```
mac-touch-agent/
  Package.swift
  Sources/
    TouchCore/          (변경 없음) 프로토콜, 서명, 페어링 코드, 디스플레이 선택
    AgentKit/           (새 라이브러리) 기존 Agent / Injector / Displays를 옮기고 아래 API 추가
    mac-touch-agent/    (기존 CLI) main.swift만 남는다. 옵션·출력은 그대로
    MacTouchAgent/      (새 실행 파일) AppKit 메뉴바 앱. `--cli …`이면 CLI 진입점으로 넘긴다
  Tests/
    TouchCoreTests/     (그대로)
    AgentKitTests/      (새) 상태 기계·일시정지·키 교체·LaunchAgent plist 생성 (CGEvent 없이)
  app/Info.plist.in     번들 Info.plist 템플릿
  build-app.sh          release 빌드 → .app 조립 → ad-hoc 서명
```

AgentKit에 추가하는 것
- `AgentController`(메인 스레드에서 쓰는 단일 진입점): `start(port:)`, `stop()`, `rotateCode()`, `setPaused(_:)`, `status` 관찰.
- `AgentStatus`: `.waiting`(Ping 없음), `.connected(receiver: 주소, rttMs: Int?, display: 이름·크기)`, `.paused`, `.needsAccessibility`, `.error(String)`(포트 사용 중 등).
  "연결됨"은 마지막 유효 Ping이 3초 안에 있을 때 (Windows의 "응답 없음" 판정과 같은 기준).
- `Agent.rekey(key:)`: 새 키와 새 nonce로 바꾸고 `ReplayGuard`를 비우며 눌린 버튼을 놓는다. 이전 코드로 서명된 패킷은 그 순간부터 서명 오류로 버려지므로 Windows는 "응답 없음"이 되고, 새 코드를 입력해야 다시 연결된다.
- `Injector.paused`: 켜면 즉시 `releaseAll()` 후 State를 적용하지 않는다. Ping·ListRequest에는 계속 답한다(연결 유지, 재개 즉시 동작).
- 리스너 실패 시 `exit` 대신 `.error` 상태. CLI는 지금처럼 메시지를 찍고 종료한다.

### 2.2 메뉴 구성

메뉴바 아이콘은 SF Symbol 템플릿 이미지(다크/라이트 자동)로 상태를 구분한다. 에셋 파일 없음.

| 상태 | 아이콘 | 첫 줄 |
|---|---|---|
| 대기 중 | `hand.tap` | 대기 중 · UDP 47800 |
| 연결됨 | `hand.tap.fill` | 연결됨 · 192.168.0.12 · 4 ms · "AirPlay 디스플레이" 1920×1080 |
| 일시정지 | `pause.circle` | 일시정지됨 |
| 권한 필요 | `exclamationmark.triangle` | 손쉬운 사용 권한 필요 |
| 오류 | `exclamationmark.triangle` | UDP 47800 사용 중 (다른 에이전트 실행 중?) |

```
● 연결됨 · 192.168.0.12 · 4 ms
  대상 화면: AirPlay 디스플레이 — 1920×1080 pt
─────────────
페어링 코드: XXXX-XXXX-XXXX        ← 클릭 시 클립보드 복사, "복사됨" 2초 표시
새 페어링 코드 발급…               ← 확인 창: "연결된 Windows에서 새 코드를 다시 입력해야 합니다"
─────────────
터치/펜 제어 일시정지  ⌘P          ← 토글 (체크 표시)
디스플레이 ▸                       ← 하위 메뉴: 이름 — W×H pt (PW×PH px) · 내장/메인/미러링, 현재 대상 체크
─────────────
손쉬운 사용 권한: 허용됨 ✓ / 미허용 → "시스템 설정 열기…"
로그인 시 자동 실행                 ← 토글
─────────────
MacTouchAgent 1.2.0 정보
종료  ⌘Q
```

- 메뉴는 열릴 때(`menuNeedsUpdate`)와 상태가 바뀔 때 갱신한다. 열린 동안에는 1초마다 지연·상태 줄만 갱신.
- 권한: 시작할 때 `AXIsProcessTrustedWithOptions(prompt: true)`를 한 번 호출하고, 이후 2초마다 `AXIsProcessTrusted()`로 확인한다. "시스템 설정 열기"는 `x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility`를 연다. 권한이 없는 동안 State는 적용하지 않는다(Ping에는 답함).
- 디스플레이 목록은 기존 `DisplayRegistry`(재구성 콜백 + 2초 확인)를 그대로 쓴다. 대상 선택은 지금처럼 Windows가 하고, 메뉴는 보기 전용이다.
- 중복 실행: 같은 번들 ID가 이미 실행 중이면 그 앱을 앞으로 가져오고 종료한다. CLI 에이전트가 포트를 쓰고 있으면 오류 상태로 안내한다.

### 2.3 페어링 코드

- 기본은 지금 CLI와 같은 **1회용**: 앱을 실행할 때마다 새 코드, 메모리에만 둔다.
- "새 페어링 코드 발급"은 `Pairing.generate()` → `Agent.rekey`. 1회용 모드에서는 디스크에 쓰지 않는다.
- 메뉴의 "재시작해도 코드 유지" 옵션을 켜면 CLI `--persist`와 같은 파일(`~/Library/Application Support/mac-touch-agent/pairing-code`, 0600)을 쓰고, 재발급 시 파일도 바꾼다.

### 2.4 로그인 시 자동 실행

- macOS 12를 지원해야 하므로 `SMAppService`(13 이상) 대신 **사용자 LaunchAgent**를 쓴다.
  - 켜기: `~/Library/LaunchAgents/<번들 ID>.plist`를 쓰고 `launchctl bootstrap gui/<uid> <plist>`.
    `ProgramArguments` = 번들 안 실행 파일 경로, `RunAtLoad` true, `KeepAlive` = `{SuccessfulExit: false}`(비정상 종료만 재시작, 메뉴의 "종료"는 정상 종료라 다시 뜨지 않음), `ProcessType` Interactive, 로그는 `~/Library/Logs/MacTouchAgent.log`.
  - 끄기: `launchctl bootout gui/<uid>/<label>` 후 plist 삭제.
  - 토글 상태는 plist 존재 여부와 그 안의 경로로 판단한다. 앱을 다른 위치로 옮겨 실행하면 경로를 새로 고친다.
- 기존 CLI 예시 `com.example.mac-touch-agent.plist`가 등록돼 있으면 같은 UDP 포트를 쓰므로 메뉴에 "CLI LaunchAgent가 실행 중" 경고를 띄운다(자동으로 지우지는 않음).

### 2.5 `build-app.sh`

```
./build-app.sh            # swift build -c release → build/MacTouchAgent.app, ad-hoc 서명
./build-app.sh --install  # 위 + /Applications(없으면 ~/Applications)로 복사
SIGN_IDENTITY="Apple Development: …" ./build-app.sh   # 개인 인증서가 있으면 그걸로 서명
```

- 번들: `Contents/MacOS/MacTouchAgent`, `Contents/Info.plist`, `Contents/Resources/`(비어 있음).
- Info.plist: `CFBundleIdentifier`, `CFBundleName`/`CFBundleDisplayName` MacTouchAgent, `CFBundleShortVersionString` 1.2.0, `LSUIElement` true, `LSMinimumSystemVersion` 12.0, `NSLocalNetworkUsageDescription`(macOS 15 로컬 네트워크 권한 문구).
- 서명: `codesign --force --options runtime --sign - MacTouchAgent.app`, 끝나면 `codesign --verify`로 확인.
- CLI 유지: `mac-touch-agent` 실행 파일은 지금처럼 따로 만들어진다. 또 `MacTouchAgent.app/Contents/MacOS/MacTouchAgent --cli [기존 옵션]`도 같은 CLI로 동작한다(터미널에서 쓰되 권한은 앱과 같은 항목을 공유).
- 알려진 제약: ad-hoc 서명은 빌드마다 서명 해시가 바뀌어 macOS가 **다시 빌드한 앱을 다른 앱으로 본다**. 다시 빌드한 뒤에는 손쉬운 사용 목록에서 MacTouchAgent를 지우고 다시 켜야 할 수 있다. README에 적고, 메뉴의 권한 상태로 바로 알 수 있게 한다.

### 2.6 테스트 (Mac)

- `swift test`: 기존 TouchCore 테스트 + AgentKit 테스트(rekey 후 이전 키 패킷 거부, 일시정지 중 State 무시·버튼 해제, 상태 판정 타이밍, LaunchAgent plist 내용).
- 앱 UI는 수동 점검표(`mac-touch-agent/README.md`에 추가): 메뉴 상태 5가지, 코드 복사·재발급, 일시정지, 권한 해제/허용, 자동 실행 켜기/재로그인/끄기.
- 주의: 이 PC(Windows)에서는 Swift 빌드를 할 수 없다. Swift 코드는 작성까지 하고, Mac에서 `swift test`와 `./build-app.sh` 결과를 받아 고친다.

## 3. Windows 대기/홈 화면

### 3.1 표시 조건과 전환

- 렌더러에 `has_picture`(render thread) 플래그를 둔다. **첫 프레임을 present할 때** 켜지고, `OnVideoStop`/`ReleaseLastFrame`에서 꺼진다.
- `IOverlayRenderer`에 영상 유무를 넘긴다: `OverlayRender(…, bool idle)`와 `OverlayWantsIdleRedraw()`.
  - `idle == true`(영상 없음, `ClearAndPresentIdle` 경로)일 때만 대기 화면을 그린다.
  - 영상이 있으면 대기 화면 코드는 전혀 실행되지 않는다. F1 패널·HUD가 꺼져 있으면 `RenderOverlay()`는 지금처럼 바로 돌아가므로, 미러링 중 프레임 경로(디코드 → VP blit → Present)는 바뀌지 않는다.
- 다시 그리기: 영상이 없을 때 4 Hz(상태 갱신용) + 마우스 이동·클릭 시 즉시(호버 표시). 창이 최소화돼 있으면 그리지 않는다.
- 전환: 첫 프레임이 보이는 순간 같은 Present에서 대기 화면 없이 영상만 나간다. 미러링이 끝나면(`OnVideoStop`) 다음 idle Present부터 대기 화면이 다시 보인다. 페이드 효과는 넣지 않는다(영상 경로에 영향 0을 유지).

### 3.2 화면 구성 (다크 테마, 창 크기에 맞춰 가운데 정렬)

```
┌──────────────────────────────────────────────────────────────┐
│  ● AirPlay 연결 대기 중   LG-gram-Receiver                    │  ← 상단 상태 배지
│                                                              │
│        ┌────────────────────────────────────────────┐        │
│        │  Mac에서 연결하기                            │        │
│        │  1. 메뉴 막대의 제어 센터 → 화면 미러링       │        │
│        │  2. "LG-gram-Receiver" 선택                  │        │
│        │ ──────────────────────────────────────────  │        │
│        │  해상도     자동 1920x1080 · 60fps · HEVC    │        │
│        │  네트워크   Wi-Fi  192.168.0.7 (NX-AC1300)   │        │
│        │             유선   192.168.1.20              │        │
│        │  터치/펜    ● 연결됨 · 3 ms · AirPlay 디스플레이 │      │
│        └────────────────────────────────────────────┘        │
│                                                              │
│   [설정 F1]  [통계 HUD F3]  [로그 F2]  [mDNS 재등록 F5]       │  ← 빠른 버튼
│   F11 전체화면 · M 음소거 · Ctrl+H HW 디코딩 · Ctrl+T 항상 위 │  ← 단축키 요약
└──────────────────────────────────────────────────────────────┘
```

상단 배지 상태 (우선순위 순)

| 조건 | 배지 |
|---|---|
| 서버 시작 실패 (`auto_restart_failed`) | 빨강 "AirPlay 서버를 시작하지 못했습니다" + 로그 보기 안내 |
| 절전에서 복귀 중 (`suspended`) | 회색 "절전 복귀 중…" |
| 광고할 네트워크 없음 | 주황 "네트워크 연결 없음 — 광고 대기" |
| 새 연결 차단 중 | 주황 "새 연결 차단 중" |
| 연결 수락됨, 영상 아직 없음 | 파랑 "연결 중…" + 송신기 IP |
| 그 외 | 초록 점 "AirPlay 연결 대기 중" |

- 터치/펜 줄은 `touch_control`이 꺼져 있으면 "꺼짐 (F1 > 터치/펜에서 켜기)"으로, 켜져 있으면 기존 `TouchStatusText` 결과를 그대로 쓴다(미러링 연결 전이면 "미러링 연결 후 활성화").
- 빠른 버튼은 기존 단축키와 같은 동작을 `UiAction`으로 보낸다: `OpenSettings`, `ToggleHud`, `ToggleLog`(새 Kind 3개), `Readvertise`(기존). 동작은 창 스레드의 `HandleKey`와 같은 함수를 호출해 한 곳에서 처리한다.
- F1 패널을 열면 대기 화면은 그대로 뒤에 보이고 패널이 위에 뜬다. HUD(F3)는 지금처럼 오른쪽 위.
- 창이 작을 때(카드 폭 < 420 px 상당)는 단축키 요약 줄을 숨기고 버튼을 두 줄로 접는다. DPI 배율은 기존 `FontScaleDpi`를 따른다.

### 3.3 입력

- 대기 화면 버튼은 마우스로 누를 수 있다(이미 모든 마우스·키 메시지가 `Overlay::OnWindowMessage`로 들어간다).
- 터치 역제어가 켜져 있어도 **영상이 없을 때는 WM_POINTER를 가로채지 않는다**(`TouchActive()`에 `has_picture` 조건 추가). 그러면 Windows가 터치를 마우스 메시지로 바꿔 줘서 버튼을 터치·펜으로 누를 수 있다. 영상이 보이기 시작하면 지금처럼 Mac으로 보낸다. 대기 화면에서는 보낼 대상도 없으므로 잃는 기능은 없다.

### 3.4 ImGui 스타일 정리 (F1 패널·HUD·대기 화면 공통)

- `ApplyTheme(scale)` 한 곳에서 설정: `WindowRounding 10`, `ChildRounding 10`, `FrameRounding 6`, `GrabRounding 6`, `TabRounding 6`, `WindowPadding (16,14)`, `FramePadding (10,6)`, `ItemSpacing (10,8)`, 테두리 1 px 저채도.
- 색: 배경 `#16181D`, 카드 `#1F232B`, 테두리 `#2C313B`, 본문 `#E6E8EC`, 보조 `#9AA3B2`, 강조(파랑) `#4C8DFF`, 성공 `#3CCB7F`, 경고 `#F2B544`, 오류 `#F0605D`. 기존 `kOk`/`kWarn`/`kDim` 상수를 이 팔레트로 바꾼다.
- 글꼴: 맑은 고딕 그대로. 대기 화면 제목·배지만 1.35배 크기(`PushFont(nullptr, size)` — ImGui 1.92 동적 글꼴), 별도 글꼴 파일을 추가하지 않는다.
- idle 배경은 렌더러의 지우기 색을 `#16181D`로 맞춘다.

### 3.5 데이터 추가 (`HudInfo`)

| 필드 | 출처 |
|---|---|
| `device_name` | `app.cfg.device_name` |
| `interfaces` (`kind`, `ipv4`, `description`) | `Readvertise()`가 고른 목록을 `App`에 저장 |
| `server_failed`, `suspended`, `connecting`, `client_ip` | 기존 `App` 상태와 `server.open_connections`, `server.client_ip()` |
| `has_picture` | 렌더러 stats |

화면에 그릴 문자열은 `BuildHomeModel(const HudInfo&) → HomeModel`(순수 함수)에서 만든다. 그리기 코드는 이 결과만 배치한다.

### 3.6 설정

- `idle_screen` (기본 `true`): 끄면 지금처럼 빈 화면. F1 > 일반에 체크박스.

### 3.7 테스트 (Windows)

- `overlay_test`: `BuildHomeModel` 상태별 배지·문구(서버 실패, 절전, 네트워크 없음, 차단, 연결 중, 대기), 터치 줄 3가지, 인터페이스 0/1/2개.
- `overlay_test`: 오프스크린 D3D11(WARP)로 대기 화면을 1280×720, 640×360, 150% DPI에서 그려 예외·assert 없이 끝나는지.
- 기존 테스트 전부 통과, `tools/build.ps1` Release 빌드.
- 성능 확인: 미러링 중 F3 HUD의 fps·late drop이 1.1.0과 같은지(1080p60, 하드웨어 디코딩), 대기 중 CPU 사용률 1% 미만.
- 수동: 앱 시작 → 대기 화면 → Mac 연결 → 첫 프레임에 화면 전환 → 미러링 중지 → 대기 화면 복귀, 절전 복귀, F5, 터치로 버튼 누르기.

## 4. 프로토콜 확장 (구버전과 호환)

### 4.1 지연 표시
Ping의 `x` 필드(오프셋 28, 지금 Ping에서는 0)에 Windows가 마지막으로 잰 RTT(ms, f32, 없으면 0)를 담는다. 구버전 에이전트는 이 필드를 보지 않으므로 영향이 없다. Mac 메뉴는 0이 아니면 "4 ms"로, 0이면 지연 없이 "연결됨"만 표시한다.

### 4.2 일시정지 알림
Pong `flags` bit3 = "에이전트 일시정지 중". Windows F1·HUD·대기 화면의 터치 상태가 "Mac에서 일시정지됨"으로 바뀐다. 구버전 수신기는 이 비트를 무시한다.

두 항목 모두 골든 패킷 테스트(Windows `touch_test`, Swift `TouchCoreTests`)에 사례를 추가한다. `TouchCore`에는 상수 하나(`pausedFlag`)와 필드 해석만 추가된다.

## 5. 범위 밖

- 핀치 줌, 세 손가락 스와이프, 키보드, 지우개 (MVP 4 2차의 다른 단계)
- Mac App Store/공증(notarization), Sparkle 같은 자동 업데이트
- Windows 쪽 Mac 디스플레이 선택 UI 변경 (F1 > 터치/펜 그대로)
