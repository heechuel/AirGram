# MVP 6: 원격 키보드 입력 전달 (1.4.0)

브랜치 `mvp6-keyboard` (main 7858332, v1.3-portrait에서 분기).
마우스 입력 전달은 범위에서 뺐다.

## 0. 목표

1. Windows 영상 창에서 누른 키를 Windows IME(`ToUnicode`)를 거치지 않고 물리 스캔코드 그대로 macOS
   `CGKeyCode`(`kVK_*`)로 바꿔 Mac에 보낸다. 한글 조합은 Mac 입력기가 한다.
2. 앱 단축키 충돌을 막고, 어떤 경우에도 Mac에 키가 눌린 채 남지 않게 한다.
3. 기존 HMAC-SHA256 UDP 채널에 하위 호환 키보드 패킷을 더하고, Mac 주입은 메인 스레드에서만 한다.

## 1. 기존 코드 관찰 (분석 근거)

- 패킷은 56바이트 고정(`"MTA1"`, 리틀 엔디언, 48바이트에 HMAC-SHA256 앞 8바이트)이고 type 1~4를 쓴다
  (`src/input/touch_protocol.h`, `mac-touch-agent/Sources/TouchCore/Protocol.swift`). Swift `decode`는 모르는
  type에서 nil을 돌려주므로 구버전 에이전트는 새 type을 조용히 버린다.
- Windows 키 처리: `WndProc`의 `WM_KEYDOWN`/`WM_SYSKEYDOWN` → `HandleKey`(F1/F2/F3/F5/F11/Esc/M/Ctrl+H/Ctrl+T).
  메시지 루프는 다른 창(로그 창)의 키도 `HandleKey`로 보낸다. F1 패널은 `Overlay::OnWindowMessage`가 먼저 받는다.
- Mac `Injector`는 에이전트 직렬 큐에서 마우스 `CGEvent`를 `.cghidEventTap`에 보낸다. 앱과 CLI 모두
  `RunLoop.main`이 돈다.
- 추론: 한국어 IME가 붙은 창에서는 `wParam`이 `VK_PROCESSKEY`가 될 수 있으므로 VK가 아니라 `lParam`의
  스캔코드(16~23비트)와 extended 비트(24)를 기준으로 매핑한다. Alt를 눌렀다 떼면 `DefWindowProc`이 메뉴
  모드로 들어가므로 전달 중에는 `WM_SYS*`도 삼킨다.

## 2. Windows 송신부

### 2.1 설정 (`config.json`)

| 키 | 기본값 | 의미 |
|---|---|---|
| `keyboard_control` | `false` | 키보드 입력 전달 (Ctrl+Alt+K로도 켜고 끔) |
| `keyboard_swap_ctrl_cmd` | `true` | Ctrl→Command, Alt→Option (끄면 Ctrl→Control) |
| `keyboard_hangul` | `"mac_switch"` (1.4.1, 1.4.0은 `"ctrl_space"`) | 한/영 키: `ctrl_space`, `right_command`, `cmd_space`, `option_space`, `shift_space` (1.4.1), `caps_lock`(실험적), `mac_switch`(Mac에서 직접 전환) |
| `keyboard_right_alt_hangul` | `true` | 오른쪽 Alt도 한/영 키 (끄면 오른쪽 Option) |

키보드는 터치와 독립된 토글이다. 페어링 코드·포트·에이전트 연결은 공유하므로, 둘 중 하나라도
켜져 있으면 `TouchSender`가 Ping을 보낸다.

### 2.2 F1 탭

"터치 / 펜" 탭 이름을 **"입력 제어"**로 바꾸고 아래에 "키보드" 섹션을 둔다. 체크박스 "키보드 입력을 Mac으로
전달 (Ctrl+Alt+K)", "Ctrl ↔ Command 바꾸기", 콤보 "한/영 키", 체크박스 "오른쪽 Alt도 한/영 키로 사용",
상태 줄, 예약 키 안내. HUD(F3)와 대기 화면에도 키보드 상태를 한 줄 보인다. 전달 중에는 창 제목에
`[키보드 → Mac]`이 붙는다.

### 2.3 전달 조건

모두 참일 때만 전달한다. `keyboard_control` 켜짐, 영상 창에 포커스, F1 패널 닫힘, 대기 화면 아님(스트리밍 중),
에이전트 `Connected`, Mac 일시정지 아님, 에이전트가 키보드 지원(Pong `kKeyboardCapable`).
조건이 깨지면 그 즉시(포커스 상실·F1·토글·절전) 또는 다음 1초 상태 갱신에서(세션 종료·일시정지·연결 끊김)
**모두 놓기**를 보낸다.

### 2.4 예약 키

전달 중에는 **F1**(설정), **F11**(전체 화면), **Ctrl+Alt+K**(전달 토글)만 Windows 앱이 처리한다. Esc, M, F2,
F3, F5, 화살표, Ctrl+C/V 등 나머지는 모두 Mac으로 간다. Win 키, Alt+Tab, Ctrl+Esc, Ctrl+Alt+Del은
전역 후킹을 하지 않으므로 Windows에 남는다. Win 키는 보내지 않는다.

### 2.5 메시지 처리

`WndProc` 맨 앞(F1 패널보다 먼저)에서 전달 조건이 참이면:

- `WM_KEYDOWN/UP`, `WM_SYSKEYDOWN/UP`: 예약 키면 `HandleKey`, 아니면 `KeyboardState::OnKey` 결과를 보내고 0 반환.
- `WM_CHAR`, `WM_SYSCHAR`, `WM_DEADCHAR`, `WM_SYSDEADCHAR`, `WM_IME_*`: 삼킨다.
- 스캔코드가 0인 입력(터치 키보드 등 합성 입력)은 `MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX)`로 구한다.
- 처음 전달할 때 `ImmAssociateContextEx(hwnd, nullptr, 0)`로 창에서 IME를 떼고, 조건이 깨지면
  `IACE_DEFAULT`로 돌려놓는다.
- `WM_KILLFOCUS`: 즉시 모두 놓기.

### 2.6 매핑 (`src/input/keyboard_map.*`, 순수 함수)

`MapScanCode(scan, extended, swap)`: PC/AT set 1 스캔코드 → `kVK_*`. 영문·숫자·기호, F1~F19, 방향키·Home/End/
PgUp/PgDn(extended), Insert→`kVK_Help`, Delete→`kVK_ForwardDelete`, Backspace→`kVK_Delete`, 키패드, NumLock→
`kVK_ANSI_KeypadClear`, ISO `\`→`kVK_ISO_Section`, JIS ¥/_. Shift L/R→`kVK_Shift`/`kVK_RightShift`,
Ctrl L/R→(스왑) `kVK_Command`/`kVK_RightCommand` 또는 `kVK_Control`/`kVK_RightControl`, 왼쪽 Alt→`kVK_Option`,
CapsLock→`kVK_CapsLock`. Win·Apps·PrintScreen·Pause·ScrollLock·미디어 키는 보내지 않는다.

`KeyboardState::OnKey`는 물리 키마다 눌렸을 때의 `kVK`를 기억한다. 누르는 중에 스왑을 바꿔도 같은 `kVK`로
놓는다. 놓기는 눌린 키에만 보내고, 자동 반복은 눌린 키면 `repeat` 플래그를 붙인 down으로 보낸다.

**한/영**: `VK_HANGUL`, 스캔코드 0xF2, 그리고 설정이 켜져 있으면 오른쪽 Alt(0x38 extended)를
한/영으로 본다. `VK_HANJA`는 무시한다. 키를 누를 때(반복 제외) 한 번만 동작하고 뗄 때는 아무것도 하지 않는다.

- `ctrl_space`: 실제 Control(스왑과 무관) down → Space down → Space up → Control up. Control이 이미 눌려
  있으면 Space만 보낸다.
- `caps_lock`: `kVK_CapsLock` down/up (실험적: 합성 CapsLock을 macOS가 입력 소스 전환으로 받지 않을 수 있다).
- `mac_switch`: 키 없이 "입력 소스 전환" 플래그만 보낸다. 에이전트가 메인 스레드에서 TIS로 바꾼다.

### 2.7 송신과 유지

`TouchSender::SendKey`는 연결돼 있고 에이전트가 키보드를 지원할 때만 보낸다. 눌린 키가 있으면 작업
스레드가 100 ms마다 같은 비트맵(이벤트 없음)을 다시 보낸다. Mac은 눌린 키가 있는데 500 ms 동안 Key
패킷이 없으면 스스로 모두 놓는다.

## 3. 프로토콜: type 5 `Key`

56바이트 레이아웃과 HMAC은 그대로다.

| 오프셋 | 크기 | Key 패킷 |
|---|---|---|
| 4 | 1 | type = 5 |
| 5 | 1 | 이벤트 `kVK` (0~127) |
| 6 | 1 | 키 플래그: 1 이벤트 있음, 2 down, 4 자동 반복, 8 모두 놓기, 16 입력 소스 전환 |
| 7 | 1 | flags (0) |
| 8 / 16 / 24 | 8 / 8 / 4 | session, agent nonce, seq (State와 같음) |
| 28 | 16 | 지금 눌린 `kVK` 128비트 비트맵 (바이트 i의 비트 j = kVK 8i+j) |
| 44 | 4 | 예약 (0) |

- 이벤트와 전체 상태를 함께 보내므로 패킷 하나가 빠져도 다음 패킷(최대 100 ms 뒤 유지 패킷)으로 맞춰진다.
- 재전송 방지: agent nonce 일치, session별 seq 증가(State와 별도의 `ReplayGuard`).
- Pong 플래그 `kKeyboardCapable`(16): 이 에이전트가 Key를 처리한다. 구버전 에이전트에는 없으므로 Windows는
  보내지 않고 "MacTouchAgent 1.4 이상 필요"를 보인다. 구버전 수신기는 이 비트를 무시한다.

## 4. Mac 에이전트

- `TouchCore/Keyboard.swift`(순수): `KeyboardState.apply(packet)` → `[KeyAction]`. 이벤트를 먼저 적용하고,
  비트맵과 비교해 남은 키를 놓고(일반 키 먼저, modifier 나중) 빠진 키를 누른다(modifier 먼저).
  `modifierFlags`는 눌린 modifier로 `CGEventFlags` 값(좌우 장치 비트 포함)을 만든다.
- `AgentKit/KeyInjector.swift`: **메인 스레드 전용**(`dispatchPrecondition`). `CGEvent(keyboardEventSource:
  virtualKey:keyDown:)`를 만들고 modifier 키는 `.flagsChanged`로, 모든 이벤트에 현재 flags를 넣고, 반복이면
  `keyboardEventAutorepeat` = 1. 입력 소스 전환은 `TISSelectInputSource`(직전 소스로, 없으면 다음 소스).
  메인 런루프 타이머(100 ms)가 500 ms 무응답을 감시한다.
- `Agent`: Key 패킷을 에이전트 큐에서 검증하고 `DispatchQueue.main.async`로 넘긴다. 일시정지(터치와
  키보드 함께), 손쉬운 사용 권한 없음, 재키잉, 중지 때 키도 모두 놓는다. 메뉴 항목은 "터치·키보드 제어
  일시정지"가 된다.
- CLI: 종료 신호 처리를 메인 큐로 옮겨 키를 놓은 뒤 끝낸다.

## 5. 테스트

- Windows `tests/keyboard_test.cpp`: 스캔코드 → `kVK` 표, Ctrl↔Cmd 스왑(누른 동안 스왑 변경 포함), 한/영 세 방식과
  오른쪽 Alt 옵션, 반복·중복·눌리지 않은 키 놓기, 모두 놓기, 골든 Key 패킷, NaN 비트 패턴 비트맵 왕복.
- Mac `TouchCoreTests`: 같은 골든 Key 패킷, 비트맵 왕복, `KeyboardState` 차이 계산·순서·flags·모두 놓기.

## 6. 변경 파일

- 신규: `src/input/keyboard_map.{h,cpp}`, `tests/keyboard_test.cpp`, `mac-touch-agent/Sources/TouchCore/Keyboard.swift`,
  `mac-touch-agent/Sources/AgentKit/KeyInjector.swift`
- 수정: `touch_protocol.h`, `touch_sender.{h,cpp}`, `config.{h,cpp}`, `overlay.{h,cpp}`, `home_model.cpp`, `main.cpp`,
  `CMakeLists.txt`(1.4.0, imm32), `Protocol.swift`, `Agent.swift`, `CommandLineAgent.swift`, `AppDelegate.swift`,
  `build-app.sh`(1.4.0), README 두 개.

## 7. 미확인 (실기기 확인 항목)

1. 그램 키보드 한/영 키가 `VK_HANGUL`/0xF2 중 무엇으로 오는지, key-up이 오는지 (로그에 1회 기록).
2. 합성 F1~F12가 Mac에서 표준 F키로 동작하는지.
3. 비밀번호 입력란(Secure Input)에서 주입이 막히는지.
4. `caps_lock` 방식의 실제 전환 여부.
5. Ctrl+Space(기본)와 `mac_switch`로 한/영이 바뀌는지, Cmd+C/V·Cmd+Tab·Option 조합·키 반복.
6. 포커스 전환(Alt+Tab)·F1·Ctrl+Alt+K·Mac 일시정지·Wi-Fi 끊김에서 눌린 키가 남지 않는지.

## 8. 1.4.1: 한/영 전환 보완 (실기기 결과)

실기기 확인(2026-12-08): 영문 입력·Ctrl↔Cmd 단축키·방향키·반복·예약 키는 정상, 한/영 전환만 Mac 입력 소스가 바뀌지 않았다. 테스트에 쓴 Mac은 오른쪽 Command로 한/영을 바꾼다.

- **관찰:** F2 로그에 그램 한/영 키가 `VK 0x15 (VK_HANGUL), scan 0x38 extended (down)`으로 기록됐다. 즉 한/영 키는 오른쪽 Alt 자리의 물리 키이며, Windows에는 정상 도착하고 한/영으로 인식됐다(IME 분리로 누락되지 않음). 그 로그 구간에서 고른 방식은 `ctrl_space`와 `caps_lock`뿐이었고 `mac_switch`로 바꾼 기록은 없다.
- **추론:** Control+Space는 그 Mac에서 입력 소스 단축키로 쓰이지 않거나 꺼져 있을 가능성이 크다(오른쪽 Command 사용). 합성 CapsLock은 macOS가 입력 소스 전환에 쓰지 않는다. TIS로 한국어 입력기를 고르면 메뉴 막대만 바뀌고 입력이 그대로인 macOS 문제가 알려져 있다(macism, kawa README).
- **미확인:** 한/영 키 한 번에 Windows가 메시지를 두 번(VK_HANGUL + 오른쪽 Alt) 보내는지. 두 번이면 전환이 두 번 일어나 제자리로 돌아온다.

변경:
1. 한/영 방식 추가: `right_command`(오른쪽 Command 탭), `cmd_space`, `option_space`, `shift_space`. 실제 Mac 키로 보내므로 스왑과 무관하다. 사용자가 이미 누르고 있는 수식 키는 그대로 둔다.
2. 같은 누름의 중복 보고 제거: 150 ms 안에 온 두 번째 한/영 누름은 무시한다(`GetMessageTime`).
3. F2 로그: 한/영 메시지를 처음 20번까지 `WM_*`, VK, 스캔코드, 시간, 보낸 키와 함께 기록한다.
4. `mac_switch`(에이전트 1.4.1): "이전 입력 소스" 대신 한국어 ↔ 영문 자판 토글. 선택 가능하고 켜진 키보드 입력 소스(`kTISPropertyInputSourceCategory = kTISCategoryKeyboardInputSource`, `IsSelectCapable`, `IsEnabled`) 중 한국어(`com.apple.inputmethod.Korean*` 또는 첫 언어 `ko`, 자판 제외)와 ASCII 자판을 고른다. 마지막으로 쓴 한국어/영문 소스를 기억한다. 한국어로 바꾼 직후 보이지 않는 1 pt 창으로 0.06초 포커스를 옮겼다 되돌린다(macism의 우회 방식). 0.25초 뒤 실제 현재 소스를 로그에 남긴다.
5. 프로토콜 변경 없음. 새 키 조합 방식은 1.4.0 에이전트에서도 동작하고, 개선된 `mac_switch`만 에이전트 1.4.1이 필요하다.
6. 실기기 확인(2026-12-08): `mac_switch`(에이전트 1.4.1)로 그램 한/영 키가 Mac 입력 소스를 정상 전환했다. Control+Space는 Spotlight 등과 겹치는 경우가 많아 `keyboard_hangul` 기본값을 `"mac_switch"`로 바꿨다(잘못된 값도 `mac_switch`로). 이미 저장된 config.json의 값은 그대로 쓴다.
