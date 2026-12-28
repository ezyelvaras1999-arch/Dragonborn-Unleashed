// KHA-OS Nordic settings adapter. Include after the configuration implementation.
#pragma once
#include "KhaosIntegrator.h"
#include <vector>
#include <cstring>
#include <float.h>

namespace NordicSettings
{
    struct Entry
    {
        KhaosHost::MenuItem item;
        volatile LONG bits;
        volatile LONG dirty;
        int itemIndex;                 // posicao em KhaosHost::Items()
        KhaosUI::Setting* setting;     // linha desta opcao na pagina (so as teclas mudam de etiqueta)
        char label[2][120];            // etiqueta dupla: o KHA-OS le uma enquanto escrevemos a outra
        volatile LONG labelSel;
        explicit Entry(const KhaosHost::MenuItem& source) : item(source), bits(0), dirty(0),
            itemIndex(-1), setting(nullptr), labelSel(0) { label[0][0] = 0; label[1][0] = 0; }
    };
    // Entries are allocated once so the atomics and SDK pointers never move.
    struct PageState
    {
        std::vector<Entry*> entries;
        std::vector<KhaosUI::Setting> settings[4][5];
        KhaosUI::Group groups[4][5] = {};
        KhaosUI::Tab tabs[4] = {};
        KhaosUI::Page page = {};
    };
    inline const char* GroupTitle(unsigned tab, unsigned group)
    {
        using KhaosHost::Tr;
        switch(tab * 5 + group)
        {
        case 0: return Tr("Profile", "Perfil", "Perfil");
        case 1: return Tr("Input bindings", "Controlos", "Controles");
        case 2: return Tr("Diagnostics", "Diagnostico", "Diagnostico");
        case 5: return Tr("Target selection", "Selecao de alvo", "Seleccion de objetivo");
        case 6: return Tr("Target switching", "Troca de alvo", "Cambio de objetivo");
        case 7: return Tr("Camera and aim", "Camara e mira", "Camara y punteria");
        case 8: return "DragonbornUnleashed";
        case 10: return "FreeCam";
        case 11: return "RaySense";
        case 12: return Tr("Beams", "Vigas", "Vigas");
        case 13: return Tr("Edges and obstacles", "Bordas e obstaculos", "Bordes y obstaculos");
        case 14: return Tr("Mounted / animation conditions", "Montada / condicoes de animacao", "Montura / condiciones de animacion");
        default: return Tr("Indicators", "Indicadores", "Indicadores");
        }
    }
    inline LONG Bits(float value)
    {
        LONG bits;
        static_assert(sizeof(bits) == sizeof(value), "Win32 float size");
        memcpy(&bits, &value, sizeof(bits));
        return bits;
    }
    inline float Value(LONG bits)
    {
        float value;
        memcpy(&value, &bits, sizeof(value));
        return value;
    }
    inline float __cdecl Read(unsigned id);
    inline void __cdecl Write(unsigned id, float value);
    inline void Refresh();
    inline void CommitCapture();
    inline void BuildBindLabel(struct Entry* entry);
    inline PageState& State()
    {
        static PageState state;
        static const bool initialized = [&]()
        {
            const auto& items = KhaosHost::Items();
            int itemIndex = -1;
            for(const auto& item : items)
            {
                ++itemIndex;
                if(item.tab < 0 || item.tab >= 4 || item.group < 0 || item.group >= 5) continue;
                const unsigned id = static_cast<unsigned>(state.entries.size());
                Entry* entry = new Entry(item);
                entry->itemIndex = itemIndex;
                entry->bits = Bits(item.defV);
                state.entries.push_back(entry);
                const unsigned group = static_cast<unsigned>(item.group);
                KhaosUI::Setting setting = { id, item.label, KhaosUI::Check };
                if(item.kind == KhaosHost::kAction || item.kind == KhaosHost::kBind) setting.kind = KhaosUI::Action;
                else if(item.kind == KhaosHost::kChoice && item.choices && item.choiceCount > 0)
                {
                    setting.kind = KhaosUI::Choice;
                    setting.choices = item.choices;
                    setting.count = static_cast<unsigned>(item.choiceCount);
                }
                else if(item.kind != KhaosHost::kToggle)
                {
                    setting.kind = KhaosUI::Slider;
                    setting.minimum = item.minV;
                    setting.maximum = item.maxV;
                }
                state.settings[item.tab][group].push_back(setting);
            }
            {   // as listas ja nao crescem: guarda o ponteiro de cada linha
                unsigned offsets[4][5] = {};
                for(Entry* entry : state.entries)
                {
                    const auto& it = entry->item;
                    entry->setting = &state.settings[it.tab][it.group][offsets[it.tab][it.group]++];
                }
            }
            for(unsigned tab = 0; tab < 4; ++tab)
            {
                unsigned count = 0;
                for(unsigned group = 0; group < 5; ++group)
                {
                    const auto& values = state.settings[tab][group];
                    if(values.empty()) continue;
                    state.groups[tab][count++] = {
                        GroupTitle(tab, group),
                        values.data(), static_cast<unsigned>(values.size()), group % 2
                    };
                }
                state.tabs[tab] = { KhaosHost::TabName(tab), state.groups[tab], count };
            }
            state.page = { 1, sizeof(KhaosUI::Page), "Dragonborn Unleashed",
                "0.4.1-dev", state.tabs, 4, Read, Write };
            return true;
        }();
        (void)initialized;
        return state;
    }
    inline float __cdecl Read(unsigned id)
    {
        auto& entries = State().entries;
        if(id >= entries.size()) return 0;
        return Value(InterlockedCompareExchange(&entries[id]->bits, 0, 0));
    }
    inline void __cdecl Write(unsigned id, float value)
    {
        auto& entries = State().entries;
        if(id >= entries.size() || !_finite(value)) return;
        Entry* entry = entries[id];
        const auto& item = entry->item;
        if(item.kind == KhaosHost::kBind)
        {
            if(KhaosHost::ArmCapture(entry->itemIndex)) BuildBindLabel(entry);
            return;
        }
        if(item.kind == KhaosHost::kToggle) value = value != 0 ? 1.0f : 0.0f;
        else if(item.kind != KhaosHost::kAction)
        {
            if(value < item.minV) value = item.minV;
            if(value > item.maxV) value = item.maxV;
        }
        InterlockedExchange(&entry->bits, Bits(value));
        InterlockedExchange(&entry->dirty, 1);
    }
    // A pagina do KHA-OS so tem acoes, por isso a captura e a da KhaosHost.h (uma so rotina):
    // a tecla/botao e lida por uma thread propria, e quem grava no .ini e este lado (thread do jogo).
    inline void SetEntryLabel(Entry* entry, const char* text)
    {
        if(!entry || !entry->setting) return;
        const LONG next = 1 - InterlockedCompareExchange(&entry->labelSel, 0, 0);
        strncpy_s(entry->label[next], sizeof(entry->label[next]), text, _TRUNCATE);
        InterlockedExchange(&entry->labelSel, next);
        entry->setting->label = entry->label[next];
    }
    // "Tecla do lock: [F]"; enquanto a captura espera, mostra o pedido de input.
    inline void BuildBindLabel(Entry* entry)
    {
        const auto& item = entry->item;
        char value[72];
        if(KhaosHost::CaptureItemIndex() == entry->itemIndex)
            sprintf_s(value, sizeof(value), "%s", KhaosHost::Tr("press a key or button... (Esc cancels)", "prima uma tecla ou botao... (Esc cancela)", "pulse una tecla o boton... (Esc cancela)"));
        else
            KhaosHost::FormatBind(KhaosHost::ReadIniI(item.sec, item.key, static_cast<int>(item.defV)), value, sizeof(value));
        char text[120];
        sprintf_s(text, sizeof(text), "%s: [%s]", item.label, value);
        SetEntryLabel(entry, text);
    }
    inline void RefreshBindLabels()
    {
        for(Entry* entry : State().entries)
            if(entry->item.kind == KhaosHost::kBind) BuildBindLabel(entry);
    }
    // Chamado no inicio de cada evento de input do jogo. Barato quando nao ha captura.
    inline void CommitCapture()
    {
        const int result = KhaosHost::CaptureCommit();
        if(result == 1) { LoadConfig(); Refresh(); }
        else if(result == 2) RefreshBindLabels();
    }
    inline void Refresh()
    {
        if(!g_iniPath[0]) return;
        PageState& state = State();
        const auto& items = KhaosHost::Items();
        unsigned offsets[4][5] = {};
        if(items.size() == state.entries.size())
        {
            for(unsigned i = 0; i < items.size(); ++i)
            {
                Entry* entry = state.entries[i];
                entry->item = items[i];
                const auto& item = entry->item;
                auto& setting = state.settings[item.tab][item.group][offsets[item.tab][item.group]++];
                if(item.kind == KhaosHost::kBind) BuildBindLabel(entry);
                else setting.label = item.label;
                if(setting.kind == KhaosUI::Choice) setting.choices = item.choices;
            }
            for(unsigned tab = 0; tab < 4; ++tab)
            {
                state.tabs[tab].title = KhaosHost::TabName(tab);
                unsigned index = 0;
                for(unsigned group = 0; group < 5; ++group)
                    if(!state.settings[tab][group].empty())
                        state.groups[tab][index++].title = GroupTitle(tab, group);
            }
        }
        for(Entry* entry : state.entries)
        {
            if(entry->item.kind == KhaosHost::kAction ||
               InterlockedCompareExchange(&entry->dirty, 0, 0)) continue;
            InterlockedExchange(&entry->bits, Bits(KhaosHost::ReadValue(entry->item)));
        }
    }
    // Called from the existing game input update, never from the host's drawing callbacks.
    inline void Flush()
    {
        if(!g_iniPath[0]) return;
        CommitCapture();
        static DWORD last = 0;
        const DWORD now = GetTickCount();
        if(now - last < 350) return;
        last = now;
        bool changed = false;
        for(Entry* entry : State().entries)
        {
            if(!InterlockedExchange(&entry->dirty, 0)) continue;
            KhaosHost::WriteValue(entry->item,
                Value(InterlockedCompareExchange(&entry->bits, 0, 0)));
            changed = true;
        }
        if(changed)
        {
            LoadConfig();
            Refresh();
        }
    }
}
KHAOS_REGISTER_SETTINGS(NordicSettings::State().page)
