// wow-tofuworld-exchange: script loader. Deployed as mod-tofu-exchange.
// The core calls Add<folder name with '-' replaced by '_'>Scripts() for each module folder in C:\azerothcore\modules.

void AddSC_tofu_exchange();

void Addmod_tofu_exchangeScripts()
{
    AddSC_tofu_exchange();
}
