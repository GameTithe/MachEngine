# MachEngine

이 저장소의 Jira 기능 티켓을 새로 작성하거나 본문 형식을 정비할 때는 [Jira 기능 티켓 템플릿](기획서/JIRA_FEATURE_TICKET_TEMPLATE.md)을 먼저 읽고 적용한다. 선행 작업이 있으면 본문에 Jira 키를 적고 `Blocks` 링크를 추가한다.

## 구현 및 설계 작업 전

[Obsidian 관리 가이드](OBSIDIAN_GUIDE.md)를 읽고 `Projects/MachEngine/MachEngine.md`에서 관련 시스템 노드를 찾는다. 수정 전에는 현재 브랜치의 코드와 테스트에서 구현 상태를 확인한다.

## 브랜치 및 PR 규칙

1. `main`에 직접 커밋하거나 푸시하지 않는다. 작업 브랜치를 로컬에서 `main`에 직접 머지하지 않는다.
2. 변경은 별도 작업 브랜치에서 커밋하고 `main`을 대상으로 PR을 올린다. `main`에는 리뷰 승인을 받은 PR을 통해서만 반영한다.
3. PR을 열면 Squash 방식으로 자동 머지를 설정한다. 필수 리뷰 승인과 설정된 검사 조건을 모두 충족하면 PR의 변경을 하나의 커밋으로 `main`에 반영한다.
