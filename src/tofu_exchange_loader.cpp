// wow-tofuworld-exchange: script loader. Deployed as mod-tofu-exchange.
// The core calls Add<folder name with '-' replaced by '_'>Scripts() for each module folder in C:\azerothcore\modules.

void AddSC_tofu_exchange();
void AddSC_tofu_exchange_membership();
void AddSC_tofu_exchange_loan();
void AddSC_tofu_exchange_assurance();
void AddSC_tofu_exchange_notes();
void AddSC_tofu_exchange_wealth();

void Addmod_tofu_exchangeScripts()
{
    AddSC_tofu_exchange();
    AddSC_tofu_exchange_membership();
    AddSC_tofu_exchange_loan();
    AddSC_tofu_exchange_assurance();
    AddSC_tofu_exchange_notes();
    AddSC_tofu_exchange_wealth();
}
