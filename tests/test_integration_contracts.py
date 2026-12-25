"""Self-contained fixture tests for the integration source-shape checker."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from check_integration_contracts import validate  # noqa: E402


class IntegrationContractTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tempdir = tempfile.TemporaryDirectory()
        self.addCleanup(self.tempdir.cleanup)
        folder = Path(self.tempdir.name)
        self.core = folder / "core"
        self.bots = folder / "playerbots"
        self.dc = folder / "dungeon-clear"
        fixtures = [
            (self.core, {
                "src/cmake/ac_macros.cmake": "MACRO(AC_ADD_SCRIPT path)\nENDMACRO()\n",
                "modules/CMakeLists.txt": (
                    "set(LOADER_FUNCTION AddModuleScripts())\nLOCALE_SCRIPT_MODULE\n"
                    "file(GLOB module_config conf/*.conf.dist)\nCopyModuleConfig(x)\n"
                ),
                "src/server/game/Scripting/ScriptDefines/WorldScript.h": (
                    "WORLDHOOK_ON_STARTUP\nvirtual void OnStartup() {}\n"
                ),
                "src/common/Configuration/Config.h": "GetOption(\n",
                "src/server/game/Handlers/MiscHandler.cpp": (
                    "void WorldSession::HandleAreaTriggerOpcode(...) {\n"
                    "if (!player->IsInAreaTriggerRadius(atEntry)) return;\n"
                    "if (sScriptMgr->OnAreaTrigger(player, atEntry)) return;\n"
                    "if (sMapMgr->PlayerCannotEnter(at->target_mapId, player, false)) return;\n"
                    "player->TeleportTo(at->target_mapId, ...); }\n"
                ),
            }),
            (self.bots, {
                "src/Bot/RandomPlayerbotMgr.cpp": (
                    "RandomPlayerbotMgr::ProcessBot\nRandomPlayerbotMgr::Refresh\n"
                ),
            }),
            (self.bots, {
                "src/Bot/PlayerbotMgr.cpp": (
                    "void PlayerbotHolder::AddPlayerBot(ObjectGuid playerGuid, uint32 masterAccountId) {\n"
                    "if (AutonomyEnrollment::LoginBlocked(playerGuid.GetCounter())) return;\n"
                    "if (botLoading.find(playerGuid) != botLoading.end()) return;\n"
                    "botLoading.emplace(playerGuid, pending); }\n"
                    "void PlayerbotHolder::AbandonPendingLogin(ObjectGuid guid) {}\n"
                    "void PlayerbotHolder::HandlePlayerBotLoginCallback(...) {\n"
                    "if (AutonomyEnrollment::LoginBlocked(holder.GetGuid().GetCounter())) {\n"
                    "AbandonPendingLogin(holder.GetGuid()); return; }\n"
                    "botSession->HandlePlayerLoginFromDB(holder); }\n"
                ),
                "src/Bot/PlayerbotMgr.h": (
                    "static bool HasPendingBotLogin(ObjectGuid guid) { return botLoading.find(guid) != botLoading.end(); }"
                ),
            }),
            (self.dc, {
                "src/mod_dungeon_clear_loader.cpp": "void Addmod_dungeon_clearScripts() {}\n",
            }),
        ]
        for base, files in fixtures:
            for relative, content in files.items():
                target = base / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(content, encoding="utf-8")

    def test_valid_contract(self) -> None:
        self.assertEqual(validate(self.core, self.bots, self.dc, ROOT), [])

    def test_missing_core_loader_contract_fails(self) -> None:
        (self.core / "modules/CMakeLists.txt").write_text("CopyModuleConfig(x)\n", encoding="utf-8")
        problems = validate(self.core, self.bots, self.dc, ROOT)
        self.assertTrue(any("core generated loader" in x for x in problems))

    def test_normal_portal_admission_required(self) -> None:
        path = self.core / "src/server/game/Handlers/MiscHandler.cpp"
        path.write_text(path.read_text().replace("PlayerCannotEnter(at->target_mapId, player, false)", "Bypass()"))
        self.assertTrue(any("ordinary dungeon portal" in x for x in validate(self.core, self.bots, self.dc, ROOT)))

    def test_cleanup_login_order_is_required(self) -> None:
        path = self.bots / "src/Bot/PlayerbotMgr.cpp"
        source = path.read_text()
        path.write_text(source.replace("botSession->HandlePlayerLoginFromDB(holder);", "")
                        .replace("if (AutonomyEnrollment::LoginBlocked(holder.GetGuid()",
                                 "botSession->HandlePlayerLoginFromDB(holder); if (AutonomyEnrollment::LoginBlocked(holder.GetGuid()"))
        self.assertTrue(any("cleanup login materialization" in x for x in validate(self.core, self.bots, self.dc, ROOT)))
        path.write_text(source.replace("botLoading.find(playerGuid)", "differentPending.find(playerGuid)"))
        self.assertTrue(any("cleanup login ingress" in x for x in validate(self.core, self.bots, self.dc, ROOT)))

    def test_missing_dependency_source_fails(self) -> None:
        (self.bots / "src/Bot/RandomPlayerbotMgr.cpp").unlink()
        problems = validate(self.core, self.bots, self.dc, ROOT)
        self.assertTrue(any("cannot read" in x for x in problems))


if __name__ == "__main__":
    unittest.main()
