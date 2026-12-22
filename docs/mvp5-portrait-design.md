# MVP 5: 그램 2in1 세로 회전 자동 대응 (1.3.0)

브랜치 `mvp5-portrait-rotation` (main 73617a5, v1.2-ui에서 분기).

## 0. 실기기 사전 검증

1.2.0에서 `config.json`에 `display_auto: false`, `display_width: 1080`, `display_height: 1920`을 넣고 M1 MacBook에서 연결했다.

| 항목 | 결과 |
|---|---|
| Mac 인식 | 네이티브 세로 확장 디스플레이 |
| F3 HUD 수신 영상 | `1080x1920 H.264 HW/VP` |
| AirPlay 광고 | `1080x1920@60fps` |
| 터치/펜 대상 화면 | `1080x1920 pt`, 비율·출력 정상 |

**관찰:** 세로로 광고한 값이 그대로 스트림 크기가 되고, `CGDisplayBounds`도 세로 크기로 바뀐다. 기존 터치 좌표 파이프라인은 세로에서도 수정 없이 맞는다.
**추론:** 시나리오 A(세로 광고)가 그램 세로 사용의 주 경로다. 시나리오 B(리시버 회전)는 보조 기능이다. 대상은 가로 스트림을 세로 화면에 채우고 싶을 때와 회전 잠금 상태 등이다.
**미확인:** iPhone/iPad 미러링에서 세로 광고가 영향을 주는지(UxPlay 문서상 송신기는 높이 기준으로 맞춤). Intel/Apple Silicon 외 macOS 버전별 차이.

## 1. 기존 코드 관찰 (분석 근거)

- `ClampAirPlayResolution`은 `h > w`이면 가로·세로를 바꿨다(세로 모니터를 가로로 강제).
- `WM_DISPLAYCHANGE`가 오면 디바운스 없이 바로 `DetectDisplay`와 `ApplyConfig`를 실행했다. 세션 중이면 재시작을 미루고, 세션이 없으면 서버를 재시작했다.
- UxPlay `/info`의 `displays[0].rotation`은 `false`로 고정이다. 미러링 RTP에는 프레임 단위 회전 플래그가 없다(UxPlay `lib/` 전체 검색 결과). 송신기 회전은 SPS 크기 변화로만 드러난다.
- 렌더러는 VP(zero-copy), 실패 시 NV12 셰이더로 그린다. 레터박스 계산은 `VideoRenderer::LetterboxRect`와 `input::LetterboxRect`, 두 곳에 같은 식으로 있다.
- 터치는 `LetterboxRect` → `FitAspect` → `NormalizeToVideo` 순서로 (0..1)을 만든다. Mac은 `CGDisplayBounds`에 곱하고, 스크롤은 화면 대비 비율로 보낸다.

## 2. 회전 감지 (목표 1)

- `DisplayMode`에 `orientation`(`dmDisplayOrientation`, `DM_DISPLAYORIENTATION`이 있을 때 0..3)을 추가한다. 세로 판정은 `dmPelsHeight > dmPelsWidth`로 한다. 회전 시 `dmPels*`가 이미 바뀐 값이므로 orientation은 로그용으로만 쓴다.
- `WM_DISPLAYCHANGE`에서는 `kDisplayTimer`(800 ms)만 다시 건다. 타이머가 만료되면 `DetectDisplay`와 `ApplyConfig`를 실행한다. 들다가 잠깐 기울어져 여러 번 바뀌어도 마지막 상태 한 번만 반영한다.
- 창 크기 변화(`WM_SIZE`)는 기존대로 즉시 렌더러에 반영한다. 화면 표시와 터치 매핑은 디바운스와 무관하게 항상 현재 창 기준이다.

## 3. 설정

| 키 | 기본 | UI (F1 > 영상) | 적용 |
|---|---|---|---|
| `auto_portrait` | `true` | `세로 회전 자동 대응` | 자동 해상도일 때 세로 모니터를 세로로 광고 (다음 연결부터) |
| `video_rotation` | `0` | `화면 회전` 0° / 90° / 180° / 270° (시계 방향) | 즉시, 연결 유지 |
| `rotate_to_fill` | `false` | `가로·세로가 다른 영상을 회전해 꽉 채우기` | 즉시, 연결 유지 |

- `ClampAirPlayResolution(w, h, keep_portrait)`: 세로이면 상한 2160x3840, 하한 360x640(가로 기준을 뒤집은 값), 짝수 보정. `keep_portrait=false`이면 기존과 같다.
- `config.json` 수동 해상도 범위: 가로형 640..3840 x 360..2160, 세로형 360..2160 x 640..3840.

## 4. 시나리오 A: 세로 해상도 광고

- 자동 해상도 + `auto_portrait`이면 그램 세로 1600x2560은 1600x2560으로, 1080x1920 모니터는 1080x1920으로 광고한다.
- 세션이 없으면 기존 로직대로 서버를 재시작하고 다시 광고한다.
- **미러링 중 회전:** 광고 방향과 모니터 방향이 달라지면 영상 상단에 알림 막대를 띄운다.
  - 문구: "화면이 세로(가로)로 바뀌었습니다. 다시 연결하면 Mac이 새 방향으로 인식합니다."
  - 버튼 `세로로 다시 연결`(또는 `가로로 다시 연결`)을 누르면 기존 `ApplyRestart`(서버 재시작) 경로를 탄다. Mac에서 다시 연결해야 할 수 있다.
  - `나중에`를 누르면 이 방향에 대해서는 다시 띄우지 않는다. 세션이 끝나면 새 방향이 자동으로 적용된다(기존 동작).
  - 다시 원래 방향으로 돌리면 알림이 사라진다.
  - 알림 막대는 마우스와 터치를 받는다. 터치 제어 중이라도 막대 안의 터치는 Mac으로 보내지 않는다.
- **세로 미지원 폴백:** 송신기 모델이 Mac(`Mac*`, `iMac*`)이고 세로로 광고했는데 3초 이상 가로 영상이 오면, 알림 막대에 "Mac이 세로 화면을 쓰지 않아 다음 연결부터 가로로 알립니다"를 띄운다. 동시에 실행 중에만 유지되는 `portrait_fallback`을 켠다. 이 값은 `auto_portrait`를 다시 켜거나 화면 방향이 바뀌면 풀린다. iPhone/iPad는 기기를 드는 방향에 따라 가로 영상이 정상이므로 제외한다.

## 5. 시나리오 B: 리시버 회전 렌더링

- 유효 회전은 `video_rotation`에, `rotate_to_fill`이 켜져 있고 회전 후 영상 방향과 창 방향이 다르면 +90°를 더한 값이다. 렌더러가 프레임마다 계산해 `VideoStats::rotation`으로 공개한다.
- 레터박스는 회전 후 크기(90°/270°는 w·h 교환)로 계산한다.
- **VP 경로:**
  - `GetVideoProcessorCaps().FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION`이면 `VideoProcessorSetStreamRotation`을 쓴다(시계 방향 enum). 디코더 텍스처에서 백버퍼로 바로 그리므로 zero-copy다.
  - 회전 기능이 없으면 디코더 텍스처를 VP로 같은 크기의 BGRA 중간 텍스처에 변환한 뒤, 셰이더가 UV를 돌려 백버퍼에 그린다. GPU 안에서 한 번 복사하고 CPU 전송은 없다.
- **셰이더 경로**(SW 디코드 등): 정점 셰이더 상수 버퍼의 회전값으로 UV를 돌린다.
- UV(화면 → 원본) 변환은 터치와 같은 식을 쓴다.

| 회전 | 원본 (sx, sy) |
|---|---|
| 0° | (u, v) |
| 90° | (v, 1−u) |
| 180° | (1−u, 1−v) |
| 270° | (1−v, u) |

## 6. 터치/펜 좌표 (목표 3)

`input::MapClientToMac(client, src, rotation, mac_aspect, point)`(순수 함수)로 변환한다.

1. 회전 후 크기로 화면상 그림 영역을 구한다(`LetterboxRect`).
2. 점을 그림 영역 기준 (u, v)로 정규화한다.
3. 위 표로 원본 프레임 좌표 (sx, sy)로 역회전한다.
4. 원본 프레임 안에서 Mac 화면 영역(`FitAspect`, 원본 픽셀 기준)으로 다시 정규화한다. 이 값을 (nx, ny)로 보내고, 0..1 밖이면 inside=false로 하고 clamp한다.
5. 제스처 임계값용 픽셀 크기는 Mac 화면 영역 × 화면 배율이다. 배율이 균일하므로 축별로 그대로 쓴다.

- Mac 에이전트와 UDP 프로토콜은 바꾸지 않는다. Mac은 지금처럼 `CGDisplayBounds`에 (nx, ny)를 곱한다.
- **스크롤:** `GestureEngine`이 원본 좌표계의 중심점 변화로 dx, dy를 만들기 때문에 회전해도 "콘텐츠가 손가락을 따라가는" 방향이 유지된다. 세로 광고(A)는 회전이 0°라 기존과 같다.
- **단위 테스트:** 0/90/180/270 × 네 모서리 → Mac (0,0)/(1,0)/(1,1)/(0,1)이 맞는지, 레터박스·Mac 막대 영역이 inside=false인지, 회전 상태에서 화면 아래로 끌기가 원본 좌표 기준 기대 방향인지 확인한다.

## 7. 변경 파일

- `src/common/display.*`: orientation, `ClampAirPlayResolution(w, h, keep_portrait)`
- `src/common/config.*`: `auto_portrait`, `video_rotation`, `rotate_to_fill`, 세로 수동 해상도 범위
- `src/input/video_geometry.h`: `RotatedSize`, `UnrotateNormalized`, `MapClientToMac`
- `src/video/video_renderer.*`: 회전 상태, VP 회전/중간 텍스처, 셰이더 상수 버퍼, `VideoStats::rotation`
- `src/protocol/airplay_server.*`: 송신기 모델(`client_model()`)
- `src/ui/overlay.*`: F1 > 영상 항목 3개, 알림 막대(버튼·닫기), HUD 회전 표시
- `src/app/main.cpp`: 디바운스 타이머, 알림 조건, 폴백, 터치 매핑 교체
- `tests/config_test.cpp`, `tests/touch_test.cpp`, `tests/overlay_test.cpp`
- 버전 1.3.0 (`CMakeLists.txt`, `vcpkg.json`)

## 8. 실기기 확인 항목

1. 자동 해상도에서 그램을 세로로 돌린 뒤 0.8초 후 광고가 세로로 바뀌는지(세션 없음)
2. 미러링 중 회전 시 알림 막대가 뜨는지, `세로로 다시 연결` 후 Mac이 세로 디스플레이로 다시 붙는지
3. 세로에서 터치 네 모서리, 두 손가락 스크롤 방향
4. `화면 회전` 90°/270°와 `꽉 채우기`에서 HUD `VP`가 유지되는지, 터치 네 모서리
5. 세로를 지원하지 않는 송신 상황에서 폴백 알림이 뜨는지(재현이 어려우면 미확인으로 남김)
