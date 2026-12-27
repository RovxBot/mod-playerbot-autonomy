#include <charconv>
#include <sstream>

#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "Operations/OperationRuntime.h"
#include "Social/DuelRuntime.h"
#include "RBAC.h"
#include "WorldScript.h"
namespace
{
class AutonomyOperationWorld final : public WorldScript
{
public:
    AutonomyOperationWorld()
        : WorldScript("AutonomyOperationWorld", {WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE,
                                                 WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_AFTER_UNLOAD_ALL_MAPS})
    {
        Configure();
    }
    void OnStartup() override
    {
        PlayerbotAutonomy::Operations().Start(sConfigMgr->GetOption<std::string>("CharacterDatabaseInfo", ""));
    }
    void OnUpdate(uint32 diff) override
    {
        PlayerbotAutonomy::Operations().Update(diff);
        PlayerbotAutonomy::UpdateDuels(diff);
    }
    void OnAfterConfigLoad(bool reload) override
    {
        if (reload)
            Configure();
    }
    void OnAfterUnloadAllMaps() override
    {
        PlayerbotAutonomy::StopDuels();
        PlayerbotAutonomy::Operations().Stop();
    }

private:
    static void Configure()
    {
        PlayerbotAutonomy::OperationSettings s;
        s.Enabled = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Enable", false) &&
                    sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.Enable", false);
        s.AssembleGroups = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.AssembleGroups", false);
        s.TrustedDungeon = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.TrustedDungeon", false);
        s.AutoExit = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.AutoExit", false);
        s.AutoEntry = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.AutoEntry", false);
        s.InnRendezvous = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.InnRendezvous", true);
        s.CatalogDungeons = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.CatalogDungeons", false);
        s.PilotProfile = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.PilotProfile", 0);
        s.PilotGuild = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.PilotGuild", 0);
        s.RealmMaxExpansion = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.RealmMaxExpansion", 0);
        s.KillSwitch = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.KillSwitch", false);
        s.MaxReal = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.MaxReal", 1);
        s.AssemblySeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.AssemblySeconds", 600);
        s.ProgressSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.ProgressSeconds", 600);
        s.RunSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.RunSeconds", 3600);
        s.CooldownSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.CooldownSeconds", 300);
        s.MapCooldownSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.MapCooldownSeconds", 900);
        s.DryRun = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.DryRun", true);
        s.MaxConcurrent = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.MaxConcurrent", 1);
        s.IntervalMs = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.IntervalMs", 5000);
        s.RefreshBudget = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.RefreshPerSecond", 4);
        s.LeaseSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.LeaseSeconds", 120);
        s.TimeoutSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.TimeoutSeconds", 90);
        s.Rules.CrossGuild = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Operations.CrossGuild", false);
        s.Rules.MinLevel = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.MinLevel", 15);
        s.Rules.MaxLevel = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.MaxLevel", 80);
        s.Rules.LevelSpread = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.LevelSpread", 5);
        s.Rules.MinItemLevel = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.MinItemLevel", 1);
        s.Rules.MaxAge = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.MaxSnapshotAgeSeconds", 30);
        s.Rules.MaxCandidates = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Operations.MaxCandidates", 512);
        PlayerbotAutonomy::Operations().Configure(s);
        PlayerbotAutonomy::DuelSettings duel;
        duel.Enabled = sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Enable", false) &&
                       sConfigMgr->GetOption<bool>("PlayerbotAutonomy.Duels.Enable", false);
        duel.IntervalSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.IntervalSeconds", 10);
        duel.MaxConcurrent = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.MaxConcurrent", 2);
        duel.DuelSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.DurationSeconds", 120);
        duel.CooldownSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.CooldownSeconds", 600);
        duel.MinLevel = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.MinLevel", 15);
        duel.MaxLevel = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.MaxLevel", 70);
        duel.SpotsPerFaction = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.SpotsPerFaction", 4);
        duel.WaitingPerFaction = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.WaitingPerFaction", 8);
        duel.TravelSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.TravelSeconds", 900);
        duel.WaitSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.WaitSeconds", 300);
        duel.RestSeconds = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.RestSeconds", 120);
        duel.LevelSpread = sConfigMgr->GetOption<uint32>("PlayerbotAutonomy.Duels.LevelSpread", 5);
        duel.Radius = sConfigMgr->GetOption<float>("PlayerbotAutonomy.Duels.Radius", 160.0f);
        duel.AllianceX = sConfigMgr->GetOption<float>("PlayerbotAutonomy.Duels.AllianceX", -9110.0f);
        duel.AllianceY = sConfigMgr->GetOption<float>("PlayerbotAutonomy.Duels.AllianceY", 400.0f);
        duel.HordeX = sConfigMgr->GetOption<float>("PlayerbotAutonomy.Duels.HordeX", 1380.0f);
        duel.HordeY = sConfigMgr->GetOption<float>("PlayerbotAutonomy.Duels.HordeY", -4370.0f);
        // The realm-wide expedition kill switch also stops new social events.
        duel.Enabled = duel.Enabled && !s.KillSwitch;
        PlayerbotAutonomy::ConfigureDuels(duel);
    }
};
class AutonomyOperationCommands final : public CommandScript
{
public:
    AutonomyOperationCommands() : CommandScript("AutonomyOperationCommands") {}
    Acore::ChatCommands::ChatCommandTable GetCommands() const override
    {
        using namespace Acore::ChatCommands;
        return {{"autonomy-operation", Handle, rbac::RBAC_PERM_COMMAND_SERVER_SHUTDOWN_FORCE, Console::Yes}};
    }

private:
    static bool Handle(ChatHandler* handler, char const* args)
    {
        if (handler->GetSession())
            return false;
        if (sConfigMgr->GetOption<int32>("Ra.MinLevel", 3) < SEC_ADMINISTRATOR)
        {
            handler->SendSysMessage(
                "Operation diagnostics require administrator-only RA admission (Ra.MinLevel >= 3).");
            return true;
        }
        std::istringstream in(args ? args : "");
        std::string action, token, extra;
        in >> action;
        if (action != "status" && action != "plan")
            return false;
        uint32 guild = 0;
        if (in >> token)
        {
            auto p = std::from_chars(token.data(), token.data() + token.size(), guild);
            if (p.ec != std::errc{} || p.ptr != token.data() + token.size() || !guild)
                return false;
        }
        if ((action == "plan" && !guild) || (in >> extra))
            return false;
        handler->SendSysMessage(PlayerbotAutonomy::Operations().Diagnose(guild));
        return true;
    }
};
}  // namespace
void AddSC_playerbot_autonomy_operation_module()
{
    PlayerbotAutonomy::RegisterCoreGroupObserver();
    new AutonomyOperationWorld();
    new AutonomyOperationCommands();
}
