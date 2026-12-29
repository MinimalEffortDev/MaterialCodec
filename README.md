# MaterialCodec

Unreal Engine 5.9의 Material, Material Instance Constant, Material Function을 AI가 JSON으로 제작하고 분석하고 편집할 수 있는 플러그인입니다. Material Layer와 Material Layer Blend 함수도 지원합니다. v2는 Custom HLSL, 접힌 서브그래프, 이름이 있는 Reroute, 그래프 코멘트와 주요 복합 설정을 지원합니다. v1 Material JSON도 가져올 수 있습니다.

## 사용법

1. 프로젝트의 `Plugins/MaterialCodec`에 플러그인을 두고 활성화합니다.
2. 콘텐츠 브라우저에서 Material, Material Instance 또는 Material Function을 우클릭하고 **Export Material to JSON**을 선택합니다.
3. JSON을 AI 또는 텍스트 편집기로 분석하고 수정합니다.
4. **Tools → Import Material from JSON…**에서 수정한 JSON을 선택합니다. 새 에셋을 만든 다음 Material Editor에서 확인하고 저장합니다.

### Material Editor에서 노드 정리

- **Arrange Nodes**는 데이터 흐름이 왼쪽에서 오른쪽으로 읽히도록 노드를 열로 배치하고, 노드 크기에 맞춰 간격을 확보합니다. Material 출력과 서브그래프 입출력 노드는 기준 위치에 둡니다. 코멘트 박스와 박스에 걸친 노드의 위치도 보존합니다.
- **Reroute Long Wires**는 한 출력에서 멀리 뻗는 여러 숫자 와이어나 특히 긴 단일 와이어를 Named Reroute로 바꿉니다. 같은 출력에서 변환한 와이어는 선언을 공유하며, 짧은 와이어는 직접 연결로 유지합니다.

노드를 선택하면 해당 그래프의 선택 항목에 적용합니다. 서브그래프를 정리하려면 그 안에서 노드를 선택합니다. 선택이 없으면 루트 그래프에 적용합니다. 두 작업은 각각 실행 취소할 수 있으며, 확인한 뒤 Material Editor에서 **Apply** 또는 **Save**를 누릅니다.

### CLI

에디터 창 없이 실행하려면 `UnrealEditor-Cmd.exe MyProject.uproject -run=MaterialCodec` 명령에 `-Mode=Export`, `-Mode=Validate`, `-Mode=Import` 중 하나를 지정합니다. UE 5.9와 플러그인이 활성화된 프로젝트를 사용합니다.

노드 정리에는 `-Mode=Arrange`, `-Mode=Reroute`, 또는 두 작업을 순서대로 실행하는 `-Mode=Cleanup`을 사용합니다. Material과 Material Function 그래프에 적용합니다. 입력은 `-Asset` 또는 `-Json`, 결과는 `-OutputAsset` 또는 `-OutputJson`으로 지정합니다. `-Graph`와 `-Nodes`로 작업 범위를 제한할 수 있습니다. 기존 에셋이나 JSON은 덮어쓰지 않습니다.

플러그인 기능을 추가할 때 에디터와 CLI에서 동일한 핵심 코드를 사용합니다.

- [영문 AI 매뉴얼과 CLI 예제](docs/AI-MANUAL.md)
- [재사용할 수 있는 Claude·Codex 스킬](skills/material-codec/SKILL.md)

`MaterialCodec.` 에디터 자동화 테스트는 JSON 왕복과 그래프 정리를 확인합니다.
