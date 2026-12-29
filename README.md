# MaterialCodec

Unreal Engine 5.9에서 Material과 Material Instance Constant를 JSON으로 내보내고, 수정한 JSON을 새 에셋으로 가져오는 플러그인입니다. v2는 Custom HLSL, 접힌 서브그래프, 이름이 있는 Reroute, 그래프 코멘트, Material Layers와 주요 복합 설정을 지원합니다. v1 Material JSON도 가져올 수 있습니다.

## 사용법

1. 프로젝트의 `Plugins/MaterialCodec`에 플러그인을 두고 활성화합니다.
2. 콘텐츠 브라우저에서 Material 또는 Material Instance를 우클릭하고 **Export Material to JSON**을 선택합니다.
3. JSON을 AI 또는 텍스트 편집기로 분석하고 수정합니다.
4. **Tools → Import Material from JSON…**에서 수정한 JSON을 선택합니다. 새 에셋을 만든 다음 Material Editor에서 확인하고 저장합니다.

에디터 창 없이 실행하려면 `UnrealEditor-Cmd.exe MyProject.uproject -run=MaterialCodec` 명령에 `-Mode=Export`, `-Mode=Validate`, `-Mode=Import` 중 하나를 지정합니다. UE 5.9와 플러그인이 활성화된 프로젝트를 사용합니다.

- [영문 AI 매뉴얼과 CLI 예제](docs/AI-MANUAL.md)
- [재사용할 수 있는 Claude·Codex 스킬](skills/material-codec/SKILL.md)

`MaterialCodec.RoundTrip`과 `MaterialCodec.AdvancedRoundTrip`은 에디터 자동화 테스트에서 실행합니다.
