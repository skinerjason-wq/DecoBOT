#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <sstream>
#include <set>

using namespace geode::prelude;

struct Input { unsigned frame; bool down; int button; bool p1; };
static std::vector<Input> s_macro;
static size_t s_next = 0;
static bool s_cheated = false;
// Clicker helper: inputs waiting for their ideal step, and macro inputs already matched
static std::vector<Input> s_pending;
static std::set<size_t> s_used;
static bool s_injecting = false;

static bool helperOn() {
    return Mod::get()->getSettingValue<bool>("clicker-helper") &&
        Mod::get()->getSettingValue<std::string>("bot") == "Off";
}

// Returns the step an input should fire on. Only early inputs can be moved.
static unsigned idealStep(unsigned now, bool down, int button, bool p1) {
    unsigned window = Mod::get()->getSettingValue<int64_t>("helper-window");
    unsigned target = now;
    for (size_t i = 0; i < s_macro.size(); i++) {
        auto const& m = s_macro[i];
        if (s_used.contains(i) || m.down != down || m.button != button || m.p1 != p1) continue;
        if (m.frame + window < now || m.frame > now + window) continue;
        s_used.insert(i);
        target = std::max(now, m.frame);
        break;
    }
    // never fire before an earlier input of the same button that is still waiting
    for (auto const& q : s_pending)
        if (q.button == button && q.p1 == p1) target = std::max(target, q.frame + 1);
    return target;
}

static std::string botMode() { return Mod::get()->getSettingValue<std::string>("bot"); }
static bool noclip() { return Mod::get()->getSettingValue<bool>("noclip"); }

static auto macroPath(GJGameLevel* level) {
    return Mod::get()->getSaveDir() /
        fmt::format("{}_{}.txt", level->m_levelID.value(), std::string(level->m_levelName));
}

class $modify(GJBaseGameLayer) {
    void handleButton(bool down, int button, bool p1) {
        if (PlayLayer::get() && botMode() == "Record")
            s_macro.push_back({ m_gameState.m_currentProgress, down, button, p1 });
        if (PlayLayer::get() && helperOn() && !s_injecting) {
            s_cheated = true;
            auto now = m_gameState.m_currentProgress;
            auto target = idealStep(now, down, button, p1);
            if (target > now) {
                s_pending.push_back({ target, down, button, p1 });
                return;
            }
        }
        GJBaseGameLayer::handleButton(down, button, p1);
    }
    void processCommands(float dt, bool half, bool last) {
        if (PlayLayer::get() && botMode() == "Play") {
            s_cheated = true;
            while (s_next < s_macro.size() && s_macro[s_next].frame <= m_gameState.m_currentProgress) {
                auto in = s_macro[s_next++];
                this->handleButton(in.down, in.button, in.p1);
            }
        }
        if (PlayLayer::get()) {
            for (auto it = s_pending.begin(); it != s_pending.end();) {
                if (it->frame > m_gameState.m_currentProgress) { ++it; continue; }
                auto in = *it;
                it = s_pending.erase(it);
                s_injecting = true;
                this->handleButton(in.down, in.button, in.p1);
                s_injecting = false;
            }
        }
        GJBaseGameLayer::processCommands(dt, half, last);
    }
};

class $modify(PlayLayer) {
    struct Fields { CCLabelBMFont* hint = nullptr; };

    // Click indicator: shrinks toward the moment of the next recorded press or release
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto hint = m_fields->hint;
        if (!hint) return;
        hint->setVisible(false);
        if (!helperOn()) return;
        s_cheated = true;
        auto now = m_gameState.m_currentProgress;
        for (auto const& m : s_macro) {
            if (m.frame < now) continue;
            unsigned left = m.frame - now;
            if (left > 120) break;
            hint->setString(m.down ? "CLICK" : "RELEASE");
            hint->setScale(0.5f + left / 120.f);
            hint->setColor(left < 12 ? ccColor3B{ 0, 255, 0 } : ccColor3B{ 255, 255, 255 });
            hint->setVisible(true);
            break;
        }
    }
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        s_macro.clear();
        s_pending.clear();
        s_used.clear();
        if (int fps = Mod::get()->getSettingValue<int64_t>("fps")) {
            auto gm = GameManager::get();
            gm->m_customFPSTarget = fps;
            gm->updateCustomFPS();
        }
        s_next = 0;
        s_cheated = false;
        std::istringstream file(file::readString(macroPath(level)).unwrapOr(""));
        Input in;
        while (file >> in.frame >> in.down >> in.button >> in.p1) s_macro.push_back(in);
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        auto size = CCDirector::get()->getWinSize();
        m_fields->hint = CCLabelBMFont::create("CLICK", "bigFont.fnt");
        m_fields->hint->setPosition({ size.width / 2, size.height * 0.75f });
        m_fields->hint->setVisible(false);
        this->addChild(m_fields->hint, 1000);
        return true;
    }
    void resetLevel() {
        PlayLayer::resetLevel();
        s_next = 0;
        s_pending.clear();
        s_used.clear();
        auto now = m_gameState.m_currentProgress;
        if (botMode() == "Record")
            std::erase_if(s_macro, [now](Input const& i) { return i.frame >= now; });
        if (now == 0) s_cheated = false;
    }
    // Cheated runs are treated as test runs so they aren't saved or submitted
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (noclip() && object != m_anticheatSpike) {
            s_cheated = true;
            return;
        }
        bool old = m_isTestMode;
        if (s_cheated) m_isTestMode = true;
        PlayLayer::destroyPlayer(player, object);
        m_isTestMode = old;
    }
    void levelComplete() {
        if (botMode() == "Record") {
            std::ostringstream file;
            for (auto& i : s_macro)
                file << i.frame << ' ' << i.down << ' ' << i.button << ' ' << i.p1 << '\n';
            if (file::writeString(macroPath(m_level), file.str()).isErr())
                log::warn("Could not save the macro");
        }
        bool old = m_isTestMode;
        if (s_cheated || noclip()) m_isTestMode = true;
        PlayLayer::levelComplete();
        m_isTestMode = old;
    }
};

static void addButton(CCLayer* layer, char const* text, CCObject* target, SEL_MenuHandler cb) {
    auto sprite = ButtonSprite::create(text);
    sprite->setScale(0.6f);
    auto menu = CCMenu::create();
    menu->addChild(CCMenuItemSpriteExtra::create(sprite, target, cb));
    menu->setPosition({ CCDirector::get()->getWinSize().width / 2, 20.f });
    layer->addChild(menu, 100);
}

class $modify(DecoPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        addButton(this, "Hacks", this, menu_selector(DecoPause::onHacks));
    }
    void onHacks(CCObject*) { openSettingsPopup(Mod::get()); }
};

class $modify(DecoEditor, EditorPauseLayer) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;
        addButton(this, "Auto Deco", this, menu_selector(DecoEditor::onDeco));
        return true;
    }
    // Adds a glow piece to every exposed side of the selected solid blocks
    void onDeco(CCObject*) {
        auto selected = m_editorLayer->m_editorUI->getSelectedObjects();
        std::vector<CCPoint> solids;
        for (auto obj : CCArrayExt<GameObject*>(m_editorLayer->m_objects))
            if (obj->m_objectType == GameObjectType::Solid) solids.push_back(obj->getPosition());

        std::vector<GameObject*> targets;
        for (auto obj : CCArrayExt<GameObject*>(selected))
            if (obj->m_objectType == GameObjectType::Solid) targets.push_back(obj);

        int id = Mod::get()->getSettingValue<int64_t>("glow-id");
        std::pair<CCPoint, float> sides[] = {
            { { 0, 30 }, 0.f }, { { 30, 0 }, 90.f }, { { 0, -30 }, 180.f }, { { -30, 0 }, 270.f }
        };
        int added = 0;
        for (auto obj : targets) {
            for (auto& [offset, rotation] : sides) {
                auto pos = obj->getPosition() + offset;
                bool covered = std::any_of(solids.begin(), solids.end(),
                    [&](CCPoint p) { return p.getDistance(pos) < 5.f; });
                if (covered) continue;
                if (auto deco = m_editorLayer->createObject(id, pos, false)) {
                    deco->setRotation(rotation);
                    added++;
                }
            }
        }
        Notification::create(added ? fmt::format("Added {} objects", added)
                                   : std::string("Select some blocks first"))->show();
    }
};
