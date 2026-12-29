# MaterialCodec

Unreal Engine 5.9 에디터에서 Material 그래프를 JSON으로 내보내고, AI나 텍스트 편집기로 수정한 JSON을 새 Material 에셋으로 가져오는 플러그인입니다.

## 사용법

1. 프로젝트의 `Plugins/MaterialCodec`에 플러그인을 두고 에디터에서 활성화합니다.
2. 콘텐츠 브라우저에서 Material 하나를 우클릭하고 **Export Material to JSON**을 선택합니다.
3. JSON을 AI에 전달해 그래프가 어떻게 동작하는지 설명하거나 변경해 달라고 요청합니다. 예를 들어 “Roughness에 연결된 노드를 찾고, 스칼라 파라미터라면 기본값을 0.65로 바꿔 JSON 전체를 반환해 줘”라고 요청할 수 있습니다. AI 서비스는 에디터 밖에서 사용합니다.
4. **Tools → Import Material from JSON…**에서 편집한 JSON을 열고 새 에셋의 위치와 이름을 지정합니다.
5. 콘텐츠 브라우저에 생성된 Material을 열어 확인하고 저장합니다. 셰이더 컴파일 오류가 있으면 에디터가 오류를 표시합니다. 기존 패키지는 덮어쓸 수 없습니다.

## JSON v1

- `format`은 `"MaterialCodec"`, `version`은 `1`입니다. `name`은 내보낸 에셋의 참고 이름입니다.
- `settings`는 Material의 편집 가능한 설정입니다. 엔진 프로퍼티 이름을 사용합니다.
- `nodes`의 각 항목에는 고유한 문자열 `id`, 식 이름의 `MaterialExpression` 접두사를 뺀 `type`, 정수 좌표 `x`, `y`, `properties`, `links`가 있습니다.
- `links`의 각 항목은 대상의 `input` 인덱스, 출발점의 `node` ID, 출발점의 `output` 인덱스를 사용합니다. 인덱스는 0부터입니다. `inputNames`, `outputNames`가 있으면 가져오기 시 핀 배열과 일치해야 합니다. 핀 이름이 빈 문자열이어도 인덱스로 연결할 수 있습니다.
- `outputs`는 `MP_BaseColor`, `MP_Roughness` 등 Material 출력 이름을 `{ "node": "노드 ID", "output": 0 }`에 연결합니다. 별도 채널 마스크가 있으면 링크에 `mask`가 있으며, 순서는 `[사용, R, G, B, A]`입니다.
- `constants`는 Material 출력에 직접 설정한 상수입니다. 텍스처와 Material Function 같은 외부 에셋은 언리얼 오브젝트 경로로 참조하므로 가져올 프로젝트에도 해당 에셋이 있어야 합니다.

일반 산술, 상수·파라미터, UV·텍스처, 기본 Material Attributes, Material Function 호출 등 지원 목록에 있는 엔진 노드를 처리합니다. 지원하지 않는 노드가 들어 있으면 내보내기를 중단하고 노드 타입을 표시합니다. Material Instance, Custom HLSL 노드, 서브그래프, 이름이 있는 Reroute, 그래프 코멘트와 일부 복합 Material 설정은 v1 범위 밖입니다. Material Function의 내부 그래프와 텍스처 데이터는 JSON에 포함되지 않습니다.

`MaterialCodec.RoundTrip` 에디터 자동화 테스트는 JSON 수정 후 가져오기, 에셋 충돌, 순환 연결 및 미지원 노드 거부를 확인합니다.
