# mac-touch-agent

Windows의 my-airplay-receiver에서 터치·펜으로 미러링 화면을 조작하면, 이 에이전트가 Mac에서 마우스 입력으로 바꿉니다. 설계는 `../docs/mvp4-touch-design.md`에 있습니다.

- 탭은 클릭, 두 번 탭은 더블클릭, 끌기는 드래그입니다.
- 0.5초 길게 누르면 오른쪽 클릭, 두 손가락으로 밀면 스크롤입니다.
- 펜은 호버로 커서를 옮기고, 펜촉으로 클릭·드래그하며, 사이드 버튼을 누른 채 찍으면 오른쪽 클릭입니다.
- **1.4: 키보드.** Windows 영상 창에서 누른 키를 물리 키 위치 그대로 Mac 키 입력으로 바꿉니다(`../docs/mvp6-keyboard-design.md`, 아래 "키보드 입력").

외부 의존성은 없습니다(Network, CryptoKit, CoreGraphics, ApplicationServices, AppKit). macOS 12 이상과 Swift 5.7 이상이 필요합니다.

두 가지 방법으로 실행할 수 있습니다. 둘은 같은 엔진(`AgentKit`)을 씁니다.

| 방법 | 특징 |
|---|---|
| **메뉴바 앱 `MacTouchAgent.app`** (1.2, 권장) | 터미널 없이 메뉴 막대에 상주합니다. 상태·지연·페어링 코드 복사·재발급·일시정지·디스플레이 목록·권한·로그인 시 자동 실행을 메뉴에서 다룹니다 |
| 명령줄 `mac-touch-agent` | 1.1과 같은 옵션입니다. 앱 안의 실행 파일에 `--cli`를 줘도 같습니다 |

## 0. 메뉴바 앱 (MacTouchAgent.app)

### 빌드

전체 Xcode가 없어도 됩니다. Command Line Tools만 있으면 됩니다(`xcode-select --install`).

```bash
cd mac-touch-agent
./build-app.sh              # swift build -c release → build/MacTouchAgent.app (ad-hoc 서명)
                            #                         + build/mac-touch-agent (명령줄)
./build-app.sh --install    # 위 + /Applications(쓰기 권한이 없으면 ~/Applications)에 복사
./build-app.sh --test       # swift test 먼저 실행 (XCTest가 있는 Xcode 필요)
```

- `swift test`(단위 테스트)는 XCTest가 Xcode에만 들어 있어서 기본 빌드와 분리했습니다. Xcode가 있으면 `--test`로 함께 돌립니다. Command Line Tools만 있는 Mac에서 `--test`가 실패하면 안내 메시지가 나옵니다.
- 개인 인증서가 있으면 `SIGN_IDENTITY="Apple Development: 이름 (TEAMID)" ./build-app.sh`로 서명할 수 있습니다.
- **ad-hoc 서명의 한계**: 다시 빌드할 때마다 서명 해시가 바뀌어 macOS가 새 앱으로 봅니다. 다시 빌드한 뒤 클릭이 안 되면 시스템 설정 > 개인정보 보호 및 보안 > 손쉬운 사용에서 MacTouchAgent를 `-`로 지우고 다시 켭니다. 메뉴의 "손쉬운 사용 권한" 줄로 바로 확인할 수 있습니다.

### 첫 실행

1. `open build/MacTouchAgent.app`(또는 Finder에서 더블클릭). Dock 아이콘 없이 메뉴 막대에 손 모양 아이콘이 생깁니다.
2. 손쉬운 사용 권한 창이 뜨면 시스템 설정에서 **MacTouchAgent**를 켭니다. 권한이 생기면 메뉴가 1초 안에 "허용됨"으로 바뀝니다. 다시 실행할 필요는 없습니다.
3. macOS 15 이상에서는 로컬 네트워크 권한 창이 뜰 수 있습니다. 허용을 누릅니다.
4. 메뉴의 **페어링 코드**를 클릭하면 클립보드에 복사됩니다. Windows F1 > 입력 제어의 페어링 코드 칸 `[XXXX] - [XXXX] - [XXXX]`에서 첫 칸에 Ctrl+V로 붙여넣으면 세 칸에 나뉘어 들어갑니다. **페어링**(또는 Enter)을 누르면 F1을 닫지 않아도 바로 저장되고 터치 제어가 켜지며, 코드 아래 상태가 `연결됨 · N ms`로 바뀝니다.

### 메뉴

| 항목 | 동작 |
|---|---|
| 상태 줄 | 대기 중 · UDP 47800 / 연결됨 · 수신기 주소 · 지연(ms) / 일시정지됨 / 손쉬운 사용 권한 필요 / 오류(포트 사용 중 등). 아이콘도 상태마다 바뀝니다 |
| 둘째 줄 | 연결 중이면 대상 화면 이름과 point 크기 |
| 페어링 코드 | 클릭하면 클립보드 복사("✓ 복사됨" 2초) |
| 새 페어링 코드 발급… | 확인 후 즉시 새 코드로 바꿉니다. 이전 코드는 그 순간 무효가 되고(에이전트 nonce도 바뀜), Windows에 새 코드를 넣어야 다시 연결됩니다. 새 코드는 클립보드에도 복사됩니다 |
| 재시작해도 코드 유지 | 기본은 꺼짐(실행마다 새 1회용 코드, 메모리에만 보관). 켜면 지금 코드를 CLI `--persist`와 같은 파일(`~/Library/Application Support/mac-touch-agent/pairing-code`, 0600)에 저장해 로그인 자동 실행 후에도 같은 코드를 씁니다. 끄면 파일을 지웁니다 |
| 터치·키보드 제어 일시정지 (⌘P) | 켜면 Windows에서 오는 터치·펜과 키보드 입력을 무시합니다(눌린 버튼과 키는 바로 놓음). 연결은 유지되고 Windows 상태에 "Mac에서 일시정지됨"이 표시됩니다 |
| 디스플레이 ▸ | 감지된 모든 디스플레이(이름 — 크기 · 내장/메인/미러링). 지금 터치가 가는 화면에 체크. 선택은 Windows F1 > 입력 제어 > 터치 대상에서 합니다 |
| 손쉬운 사용 권한 | 허용됨 ✓, 또는 "허용하기…"로 시스템 설정의 해당 화면을 바로 엽니다 |
| 로그인 시 자동 실행 | `~/Library/LaunchAgents/local.myairplayreceiver.MacTouchAgent.plist`를 만들거나 지웁니다(macOS 12 호환). 다음 로그인부터 적용되고, 메뉴의 "종료"로 끈 앱은 다시 뜨지 않습니다(비정상 종료만 재시작). 로그: `~/Library/Logs/MacTouchAgent.log` |
| 종료 (⌘Q) | 눌린 버튼을 놓고 끝냅니다 |

- 1.1의 예시 CLI LaunchAgent(`com.example.mac-touch-agent`)가 등록돼 있으면 같은 UDP 포트를 써서 앱이 "오류"가 됩니다. 메뉴에 경고가 보이면 `launchctl bootout gui/$(id -u)/com.example.mac-touch-agent` 후 `~/Library/LaunchAgents/com.example.mac-touch-agent.plist`를 지웁니다.
- 로그인 자동 실행과 1회용 코드를 함께 쓰면 로그인할 때마다 코드가 바뀝니다. 매번 입력하기 싫다면 "재시작해도 코드 유지"를 켭니다.
- 지연(ms)은 Windows 수신기 1.2 이상이 Ping에 실어 보낸 값입니다. 1.1 수신기와 연결하면 지연 없이 "연결됨"만 보입니다.

### 명령줄 모드 (`--cli`)

```bash
build/MacTouchAgent.app/Contents/MacOS/MacTouchAgent --cli --list-displays
build/MacTouchAgent.app/Contents/MacOS/MacTouchAgent --cli --persist --verbose
```

옵션은 아래 "2. 옵션"과 같습니다. 이때 손쉬운 사용 권한은 실행한 터미널 앱에 부여됩니다.

## 1. 명령줄 에이전트 빌드

`./build-app.sh`가 `build/mac-touch-agent`도 함께 만듭니다. 직접 빌드하려면:

```bash
cd mac-touch-agent
swift build -c release     # 결과: .build/release/mac-touch-agent (와 MacTouchAgent 실행 파일)
swift test                 # Xcode가 있을 때: 프로토콜·서명·페어링·AgentKit 테스트 (Windows와 같은 골든 패킷)
```

원하는 곳에 복사해 두면 편합니다. 아래 예는 `~/bin`에 둡니다.

```bash
mkdir -p ~/bin && cp .build/release/mac-touch-agent ~/bin/
```

## 2. 옵션

| 옵션 | 설명 |
|---|---|
| `--list-displays` | 연결된 모든 디스플레이의 ID, 이름, 크기(point·pixel), 위치, 메인·내장·미러 여부를 출력하고 끝냅니다 |
| `--display auto\|main\|<ID>` | 조작할 디스플레이입니다. 기본값 `auto`는 Windows의 F1 > 입력 제어 > "터치 대상" 선택을 따릅니다. `main`이나 `<ID>`를 주면 Windows 선택과 상관없이 그 디스플레이로 고정합니다 |
| (페어링 옵션 없음) | 실행할 때마다 새 **1회용** 페어링 코드를 만듭니다. 메모리에만 있고 디스크에 쓰지 않습니다 |
| `--persist` | 집처럼 고정된 환경용입니다. 저장된 코드를 계속 씁니다(없으면 만들어 저장) |
| `--rotate-token` | 저장된 코드를 즉시 버리고 새 코드로 바꿔 저장한 뒤, `--persist`처럼 실행합니다. 예전 `--new-code`도 같은 동작입니다 |
| `--forget-token` | 저장된 코드 파일을 지우고 끝냅니다. 이후에는 1회용 코드만 씁니다 |
| `--show-code` | 저장된 코드를 출력하고 끝냅니다(저장된 코드가 없으면 알려 줍니다) |
| `--port <n>` | UDP 포트입니다. 기본값은 47800이며 Windows F1 설정과 같아야 합니다 |
| `--invert-scroll` | 두 손가락 스크롤 방향을 반대로 바꿉니다 |
| `--verbose` | 버튼 변화, 거부된 패킷, 디스플레이 목록 전송을 모두 기록합니다 |

### 페어링 코드 보관 방식

- **기본(1회용)**: 에이전트를 켤 때마다 코드가 바뀝니다. 코드는 메모리에만 있으므로, 에이전트를 끄면 누가 그 코드를 봤더라도 쓸모가 없습니다. 대신 켤 때마다 Windows F1 > 입력 제어 > 페어링 코드에 새 코드를 넣어야 합니다.
- **`--persist`**: 코드를 `~/Library/Application Support/mac-touch-agent/pairing-code`(폴더 0700, 파일 0600)에 저장하고 계속 씁니다. LaunchAgent로 로그인 시 자동 실행할 때 필요합니다.
- **`--rotate-token`**: 코드가 노출됐다고 생각되면 바로 실행합니다. 예전 코드는 즉시 무효가 되고, Windows에 새 코드를 넣어야 합니다.

### 이미 저장된 코드 파일 처리 (이전 버전을 쓰셨다면)

이전 버전은 첫 실행 때 코드를 위 경로에 항상 저장했습니다. 새 버전은 기본(1회용) 모드에서 이 파일을 읽지 않고, 시작할 때 "a stored pairing code exists … not used" 안내만 보여 줍니다. 아래 중 하나를 고릅니다.

| 원하는 방식 | 할 일 |
|---|---|
| 1회용 코드만 쓰기(권장) | `mac-touch-agent --forget-token` 한 번 실행해 파일을 지웁니다. 직접 지우려면 `rm ~/Library/Application\ Support/mac-touch-agent/pairing-code` |
| 고정 코드 계속 쓰기 | `--persist`로 실행합니다. 예전 코드가 노출됐을 수 있으면 `--rotate-token`으로 한 번 바꾼 뒤 `--persist`로 씁니다 |
| LaunchAgent 자동 실행 | plist의 `ProgramArguments`에 `--persist`를 추가합니다(1회용 코드는 로그 파일에서만 볼 수 있어 불편합니다) |

Windows 쪽 `config.json`의 `touch_token`에도 예전 코드가 남아 있습니다. 1회용 모드에서는 새 코드를 넣으면 덮어써지므로 따로 지울 필요는 없습니다.

## 3. 첫 실행과 권한

```bash
~/bin/mac-touch-agent --list-displays   # 디스플레이 확인
~/bin/mac-touch-agent                   # 에이전트 실행
```

처음 실행하면 다음 일이 일어납니다.

1. 페어링 코드(`XXXX-XXXX-XXXX`)를 만들어 화면에 보여 줍니다.
2. 손쉬운 사용 권한을 요청합니다.
   - 시스템 설정 > 개인정보 보호 및 보안 > 손쉬운 사용에서, 에이전트를 실행한 앱(터미널, iTerm 등)을 켭니다.
   - 에이전트는 권한이 생길 때까지 기다렸다가 자동으로 계속합니다.
   - 권한을 켠 뒤에도 클릭이 안 되면 에이전트를 `Ctrl+C`로 끄고 다시 실행합니다.
3. macOS 15 이상에서는 "로컬 네트워크의 기기를 찾도록 허용"하는 창이 뜰 수 있습니다. 허용을 누릅니다.
   - 창을 놓쳤다면 시스템 설정 > 개인정보 보호 및 보안 > 로컬 네트워크에서 해당 앱을 켭니다.
4. macOS 방화벽이 켜져 있으면 들어오는 연결을 허용할지 묻습니다. 허용을 누릅니다.

## 4. Windows 쪽 설정

1. my-airplay-receiver를 실행하고 Mac에서 화면 미러링을 시작합니다.
2. Windows에서 `F1`을 누르고 "입력 제어" 탭으로 갑니다.
3. "터치·펜으로 Mac 조작"을 켭니다.
4. 페어링 코드에 Mac에 표시된 코드를 넣고 Enter를 누르거나 다른 곳을 클릭합니다.
5. 상태가 "연결됨 <Mac 주소> (RTT … ms, 대상 화면 …x… pt)"로 바뀌면 준비가 끝났습니다. F3 HUD에도 같은 상태가 나옵니다.
6. `F1`로 설정 창을 닫습니다. 설정 창이 열려 있는 동안에는 터치가 Mac으로 가지 않습니다.

Mac 주소는 미러링 연결에서 자동으로 알아냅니다. IPv4이든 IPv6 링크 로컬(`fe80::…%zone`)이든 그대로 씁니다.

## 5. 테스트 순서

각 단계에서 기대 결과가 안 나오면 다음 단계로 가지 말고 아래 "문제 해결"을 봅니다.

1. **빌드 테스트**: `swift test`가 모두 통과합니다. 골든 패킷 테스트가 통과하면 Windows와 키·바이트 배치·서명이 일치합니다.
2. **디스플레이 확인**: `--list-displays`의 출력에서 메인 디스플레이(`main`)의 point 크기를 확인합니다. MacBook Air M1의 기본값은 1440x900 또는 1470x956 pt입니다.
3. **에이전트 실행**: 로그에 `Listening on UDP 47800 (IPv4 + IPv6)`가 보입니다.
4. **연결**: Windows에서 미러링 중에 코드를 넣으면 다음 두 가지가 보입니다.
   - Mac 로그: `Receiver connected from …`
   - Windows 상태: "연결됨"
   - 코드가 틀리면 Mac 로그에 `Dropped … packet(s) … (pairing code mismatch?)`가 나오고 Windows는 "에이전트 응답 없음"으로 남습니다.
5. **이동과 탭**: 미러링 화면의 한 점을 탭하면 Mac 커서가 같은 위치로 가서 클릭합니다. 네 모서리와 가운데를 탭해 위치가 맞는지 봅니다.
6. **더블클릭**: Finder에서 폴더를 두 번 탭하면 열립니다.
7. **드래그**: 창 제목 표시줄을 끌어 창을 옮깁니다. 텍스트를 끌어 선택합니다.
8. **오른쪽 클릭**: 바탕화면을 0.5초 길게 누르면 메뉴가 뜹니다.
9. **스크롤**: Safari에서 두 손가락으로 위아래로 밉니다. 내용이 손가락을 따라 움직입니다. 반대라면 `--invert-scroll`로 다시 실행합니다.
10. **펜**: 펜을 화면 위에 띄우면 커서가 따라옵니다. 펜촉으로 찍으면 클릭이고, 사이드 버튼을 누른 채 찍으면 오른쪽 클릭입니다.
11. **끊김 대응**: 드래그 중에 Windows의 Wi-Fi를 끕니다. Mac에서 0.5초 안에 버튼이 놓이고(로그 `releasing`), 버튼이 눌린 채로 남지 않습니다.
12. **끄기**: Windows에서 토글을 끄면 화면 터치가 다시 Windows 기본 동작으로 돌아갑니다. 미러링 품질(fps, 지연)은 토글과 상관없이 같아야 합니다.

### 키보드 입력 (1.4)

Windows 수신기 1.4와 MacTouchAgent 1.4가 모두 필요합니다. 구버전 에이전트에 연결하면 Windows에 "1.4 이상으로 업데이트하세요"가 보이고 키는 보내지 않습니다. 같은 페어링 코드·포트·손쉬운 사용 권한을 씁니다.

1. Windows `F1 > 입력 제어 > 키보드`에서 "키보드 입력을 Mac으로 전달"을 켜거나, 영상 창에서 `Ctrl+Alt+K`를 누릅니다(터치와 따로 켜고 끕니다).
2. 미러링 영상 창을 클릭해 포커스를 줍니다. 창 제목에 `[키보드 → Mac …]`이 붙으면 전달 중입니다.
3. 기본 매핑: Ctrl = ⌘ Command(끄면 Control), Alt = Option, 한/영(전용 키·오른쪽 Alt) = "Mac에서 직접 전환"(1.4.1 기본값, 에이전트가 한국어 ↔ 영문 자판을 직접 바꿈). 한글 조합은 Mac 입력기가 합니다.
4. 한/영 방식(F1 > 입력 제어 > 한/영 키)은 **Mac에서 평소 쓰는 전환 키와 같은 것**을 고릅니다: Control+Space(macOS 기본), 오른쪽 Command 한 번, Command+Space, Option+Space, Shift+Space, CapsLock(실험적), "Mac에서 직접 전환". 키 조합은 실제 Mac 키로 보내므로 Ctrl ↔ Command 바꾸기와 무관합니다.
   - 오른쪽 Command: 오른쪽 Command로 한/영을 바꾸는 Mac 앱용입니다. 그 앱이 Karabiner-Elements처럼 HID 단계에서 키를 바꾸면 합성 키를 보지 못하므로 "Mac에서 직접 전환"을 쓰세요.
   - Mac에서 직접 전환(1.4.1): 에이전트가 한국어 입력 소스와 영문 자판(ABC 등)을 직접 오갑니다. macOS가 API로 고른 한국어 입력기를 바로 적용하지 않는 문제가 있어, 전환 직후 0.06초 동안 보이지 않는 작은 창으로 포커스를 옮겼다 되돌립니다.
5. 전달 중에도 Windows가 쓰는 키는 `F1`(설정), `F11`(전체 화면), `Ctrl+Alt+K`(끄기)뿐입니다. Esc·화살표·Ctrl+C/V 등은 모두 Mac으로 갑니다. Win 키, Alt+Tab, Ctrl+Alt+Del은 Windows에 남습니다.
6. 창을 떠나거나(Alt+Tab, 클릭), F1, Ctrl+Alt+K, 미러링 종료, 절전, Mac 일시정지 때 눌린 키는 모두 놓입니다. Windows가 조용해지면 에이전트가 0.5초 뒤 스스로 놓습니다(로그 `No key packets for 500 ms … releasing`).

확인할 것: 영문·한글 입력과 한/영 전환, ⌘C/⌘V, ⌘Tab, Option 조합, 키 반복, F1~F12, 비밀번호 칸, 키를 누른 채 Alt+Tab 했을 때 키가 남지 않는지.

### 터치 대상 화면 (디스플레이가 3개 이상이어도 선택)

Windows의 F1 > 입력 제어 > "터치 대상" 드롭다운에 Mac에 연결된 모든 디스플레이가 이름과 해상도로 나옵니다. 고르면 바로 바뀌고, 에이전트를 다시 실행할 필요가 없습니다.

| Windows 선택 | Mac에서 조작되는 화면 |
|---|---|
| 자동 (AirPlay 화면 우선), 기본값 | 이름이 이 수신기 이름(예: `DESKTOP-… AirPlay`)과 같은 디스플레이입니다. HDMI 모니터가 함께 있어도 AirPlay 화면을 먼저 고릅니다. 같은 화면 미러링이라 그런 디스플레이가 없으면 에이전트가 고릅니다(확장 화면, 없으면 MacBook 화면) |
| 특정 디스플레이 (예: `Built-in Retina Display — 1470x956 pt (2940x1912 px) · 내장 · 메인`) | 그 디스플레이(CGDirectDisplayID)입니다 |

- 디스플레이를 연결·분리하거나 해상도·미러링을 바꾸면 에이전트가 `Displays changed (list vN): …`를 찍고, Windows 목록이 1~2초 안에 자동으로 바뀝니다.
- 고른 디스플레이가 분리되면 "자동"으로 안전하게 대체하고, Windows에 "(연결 안 됨)"과 경고가 보입니다. 같은 이름의 화면이 다시 연결되면(ID가 바뀌어도) 자동으로 다시 그 화면을 씁니다.
- 바뀔 때마다 Mac 로그에 `Receiver target … -> display <ID>, …x… pt at (x, y) (이유)`가 한 번 찍힙니다.
- 상태에 "에이전트가 구버전"이 보이면 Mac의 에이전트를 새 버전으로 다시 빌드합니다.

테스트: 내장 + HDMI + AirPlay(확장)로 연결한 뒤 드롭다운에 세 화면이 모두 보이는지 확인합니다. 각각 골라 PC 화면의 네 모서리를 탭하고, Mac 커서가 그 화면의 모서리로 가는지 봅니다. HDMI를 고른 채 케이블을 뽑으면 "자동"(AirPlay 화면)으로 넘어가는지 봅니다.

## 6. 로그인 시 자동 실행 (명령줄 에이전트, 선택)

메뉴바 앱을 쓴다면 메뉴의 "로그인 시 자동 실행"만 켜면 됩니다. 아래는 명령줄 에이전트용입니다(둘을 함께 등록하지 마세요. 같은 포트를 씁니다).

`com.example.mac-touch-agent.plist`의 `YOU`(실행 파일 경로와 로그 경로 두 곳)를 실제 사용자 이름으로 바꿉니다(launchd는 `~`를 풀지 않습니다). 예시 plist는 `--persist`로 실행합니다(로그인할 때마다 코드가 바뀌면 Windows에 넣을 수 없기 때문입니다). 처음 한 번 터미널에서 `mac-touch-agent --rotate-token`을 실행해 새 고정 코드를 만들고, Windows에 넣은 뒤 `Ctrl+C`로 끕니다. 그다음 아래 명령을 실행합니다.

```bash
cp com.example.mac-touch-agent.plist ~/Library/LaunchAgents/
launchctl bootstrap gui/$(id -u) ~/Library/LaunchAgents/com.example.mac-touch-agent.plist
```

이 경우 손쉬운 사용 권한은 터미널이 아니라 `mac-touch-agent` 실행 파일 자체에 줘야 합니다. 손쉬운 사용 목록의 `+` 버튼으로 실행 파일을 추가합니다. 로그는 `~/Library/Logs/mac-touch-agent.log`에 남습니다(2.0부터: 다른 사용자도 읽을 수 있는 `/tmp` 대신). `--persist`로 저장된 코드는 시작할 때 로그에 찍히지 않으니 `mac-touch-agent --show-code`로 확인합니다.

끄려면 `launchctl bootout gui/$(id -u)/com.example.mac-touch-agent`를 실행합니다.

## 문제 해결

| 증상 | 확인할 것 |
|---|---|
| Windows가 "에이전트 응답 없음" | 코드가 같은지 확인합니다. 1회용 모드에서는 에이전트를 다시 켤 때마다 코드가 바뀝니다(`--persist`라면 `--show-code`). 포트가 같은지, Mac 방화벽과 로컬 네트워크 권한이 허용됐는지도 봅니다 |
| Windows가 "미러링 연결 대기 중" | 미러링이 연결돼 있어야 Mac 주소를 압니다 |
| 연결됐는데 커서가 안 움직임 | 손쉬운 사용 권한을 확인하고 에이전트를 다시 실행합니다. 메뉴바 앱이 "일시정지됨"인지도 봅니다. 앱을 다시 빌드했다면 손쉬운 사용 목록에서 MacTouchAgent를 지우고 다시 켭니다 |
| 메뉴바 앱이 "오류: UDP 47800 …" | 터미널의 `mac-touch-agent`나 CLI LaunchAgent가 같은 포트를 쓰고 있습니다. 그것을 끄고 메뉴의 "다시 시도"를 누릅니다 |
| 메뉴바 아이콘이 안 보임 | 메뉴 막대가 꽉 찼을 수 있습니다. 다른 아이콘을 줄이거나, `pgrep -l MacTouchAgent`로 실행 중인지 봅니다 |
| 위치가 어긋남 | Mac 로그의 `Receiver target … -> display …`가 원하는 화면인지 봅니다. `--display`로 고정했다면 그 디스플레이가 맞는지 봅니다. Mac 해상도를 바꿨다면 연결 상태의 pt 크기가 바뀌었는지 확인합니다 |
| `Ignored packets … not a local network address` | 사설·링크 로컬 주소에서 온 패킷만 받습니다. 같은 공유기에 연결돼 있는지 확인합니다 |

## 보안

- 2.0부터(프로토콜 `MTA2`) 모든 패킷은 AES-256-GCM으로 암호화·인증됩니다. 키는 페어링 코드에서 PBKDF2-HMAC-SHA256(600,000회)으로 만들고, Windows→Mac과 Mac→Windows 방향마다 다른 키를 씁니다. 포인터 좌표·키 입력은 같은 네트워크에서도 읽을 수 없고, 코드가 다르면 응답하지 않습니다.
- 1.x 수신기(`MTA1`)의 패킷은 받지 않습니다. 메뉴에 "Windows 수신기를 2.0으로 업데이트하세요"가 보이면 Windows 쪽을 2.0으로 올립니다.
- State·Key 패킷은 에이전트가 실행될 때마다 바뀌는 nonce를 담아야 하고, 순번이 늘어나야 받아들여집니다. 녹화된 패킷을 다시 보내는 공격을 막습니다. 재전송 기록이 가득 차면 nonce를 새로 뽑아 이전 패킷을 모두 무효로 만듭니다(수신기는 1초 안에 자동으로 다시 연결).
- 검증에 실패한 패킷을 보낸 연결은 바로 끊고, 30초 동안 유효한 패킷이 없는 연결도 정리합니다(최대 64개).
- 사설·링크 로컬·루프백 주소에서 온 패킷만 처리합니다.
- 기본은 실행마다 바뀌는 1회용 코드이고 디스크에 남지 않습니다. 고정 코드(`--persist`)를 쓰다가 노출이 의심되면 `--rotate-token`으로 바로 바꾸고 Windows에 다시 입력합니다.
- 디스플레이 목록 응답(`MTL2`)도 같은 방식으로 암호화되고, 이번 실행의 Pong을 받은 수신기(nonce 일치)에게만 보냅니다.
