// スキーマ差分から SQL を生成し、履歴テーブルで適用を管理する。
// 差分の元は直前の migration に保存した snapshot (DB の introspection はしない)。
#pragma once
#include "orm/migrate/cli.hpp"
#include "orm/migrate/diff.hpp"
#include "orm/migrate/runner.hpp"
#include "orm/migrate/snapshot.hpp"
