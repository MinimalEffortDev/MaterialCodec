# MaterialCodec

Unreal Engine 5.9의 Material, Material Instance Constant, Material Function을 AI가 JSON으로 제작하고 분석하고 편집할 수 있는 플러그인입니다. Material Layer와 Material Layer Blend 함수도 지원합니다. v2는 Custom HLSL, 접힌 서브그래프, 이름이 있는 Reroute, 그래프 코멘트와 주요 복합 설정을 지원합니다. v1 Material JSON도 가져올 수 있습니다.

## 사용법

1. 프로젝트의 `Plugins/MaterialCodec`에 플러그인을 두고 활성화합니다.
2. 콘텐츠 브라우저에서 Material, Material Instance 또는 Material Function을 우클릭하고 **Export Material to JSON**을 선택합니다.
3. JSON을 AI 또는 텍스트 편집기로 분석하고 수정합니다.
4. **Tools → Import Material from JSON…**에서 수정한 JSON을 선택합니다. 새 에셋을 만든 다음 Material Editor에서 확인하고 저장합니다.
5. 기존 에셋을 편집하려면 콘텐츠 브라우저에서 내보낸 에셋을 우클릭하고 **Apply MaterialCodec JSON…**을 선택합니다. 변경 목록을 확인하고 적용합니다. 한 번에 실행 취소할 수 있으며, 적용한 에셋은 에디터에서 저장합니다.

### Material Editor에서 노드 정리

- **Arrange Nodes**는 데이터 흐름을 왼쪽에서 오른쪽으로 배치하고, 제목과 핀, 미리보기와 펼친 Custom 코드의 크기에 맞춰 간격을 확보합니다. 한 노드에 모이는 입력은 핀 순서대로 배치하고 입력 열의 가운데를 받는 노드에 맞춥니다. Material 출력, 서브그래프 입출력 노드, 코멘트 박스와 박스에 걸친 노드는 기준 위치에 둡니다.
- **Reroute Long Wires**는 먼 곳으로 뻗는 숫자 및 텍스처 오브젝트 와이어를 Named Reroute로 바꿉니다. 같은 출력의 변환된 와이어는 선언을 공유합니다. 매개 변수 이름이나 보내는 노드의 제목을 쓰고, Custom 출력은 설명이나 대상 입력 핀 이름을 사용합니다. 둘 다 없으면 `Result`를 쓰며, 중복 이름에는 번호를 붙입니다. 짧은 와이어와 바로 옆 열로 향하는 단일 연결은 직접 연결로 유지합니다.

노드를 선택하면 해당 그래프의 선택 항목에 적용합니다. 서브그래프를 정리하려면 그 안에서 노드를 선택합니다. 선택이 없으면 루트 그래프에 적용합니다. 두 작업은 각각 실행 취소할 수 있으며, 확인한 뒤 Material Editor에서 **Apply** 또는 **Save**를 누릅니다.

### CLI

에디터 창 없이 실행하려면 `UnrealEditor-Cmd.exe MyProject.uproject -run=MaterialCodec` 명령에 `-Mode=Export`, `-Mode=Validate`, `-Mode=Import` 중 하나를 지정합니다. UE 5.9와 플러그인이 활성화된 프로젝트를 사용합니다.

기존 에셋을 고칠 때는 다음 순서로 실행합니다.

```text
-Mode=Export -Asset=/Game/Materials/M_Example.M_Example -Json=Original.json
-Mode=Import -InPlace -DryRun -Asset=/Game/Materials/M_Example.M_Example -Json=Edited.json
-Mode=Import -InPlace -Asset=/Game/Materials/M_Example.M_Example -Json=Edited.json
```

내보낸 JSON의 `source`와 유지할 노드의 ID를 보존합니다. 미리보기에는 추가·삭제·변경된 노드, 연결, 설정이 표시됩니다. 적용은 임시 복제본의 셰이더 검사에 성공한 경우에만 진행합니다. 내보낸 뒤 에셋이나 디스크의 패키지가 바뀌었다면 다시 내보내고 수정 사항을 옮깁니다. Material Function은 기존 호출의 입력과 출력을 이어 주기 위해 핀 시그니처를 유지해야 합니다.

노드 정리에는 `-Mode=Arrange`, `-Mode=Reroute`, 또는 두 작업을 순서대로 실행하는 `-Mode=Cleanup`을 사용합니다. Material과 Material Function 그래프에 적용합니다. 입력은 `-Asset` 또는 `-Json`, 새 결과 경로는 `-OutputAsset` 또는 `-OutputJson`으로 지정합니다. `-Graph`와 `-Nodes`로 작업 범위를 제한할 수 있습니다.

기존 Material의 배치를 제자리에서 정리하려면 정리 모드에 `-InPlace`를 명시하고 `-Asset` 또는 `-AssetList`를 지정합니다. `-AssetList`는 한 줄에 오브젝트 경로 하나를 적은 UTF-8 텍스트 파일입니다. `-Mode=Export -AssetList=<파일> -JsonDir=<폴더>`로 여러 에셋을 내보낼 수 있습니다. `-CheckRoundTrip`을 더하면 JSON을 검증하고 재내보낸 결과까지 비교합니다.

플러그인 기능을 추가할 때 에디터와 CLI에서 동일한 핵심 코드를 사용합니다.

- [영문 AI 매뉴얼과 CLI 예제](docs/AI-MANUAL.md)
- [재사용할 수 있는 Claude·Codex 스킬](skills/material-codec/SKILL.md)

`MaterialCodec.` 에디터 자동화 테스트는 JSON 왕복, 그래프 정리, 제자리 적용과 실행 취소를 확인합니다.
