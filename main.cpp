#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

using namespace geode::prelude;

struct Run { int x, y, len; ccColor3B color; };

static int const RES[] = {16, 24, 32, 48, 64, 80, 96, 128, 160, 200};
static int const LEVELS[] = {3, 4, 6, 8, 16, 32};
static int const SIZES[] = {3, 5, 6, 10, 15};

static bool same(ccColor3B a, ccColor3B b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

// Color RGB a ajuste HSV sobre un objeto blanco
static ccHSVValue toHSV(ccColor3B c) {
    float r = c.r / 255.f, g = c.g / 255.f, b = c.b / 255.f;
    float hi = std::max({r, g, b}), lo = std::min({r, g, b}), d = hi - lo;
    float h = 0.f;
    if (d > 0.f) {
        if (hi == r) h = 60.f * std::fmod((g - b) / d, 6.f);
        else if (hi == g) h = 60.f * ((b - r) / d + 2.f);
        else h = 60.f * ((r - g) / d + 4.f);
    }
    if (h > 180.f) h -= 360.f;
    if (h < -180.f) h += 360.f;
    float s = hi > 0.f ? d / hi : 0.f;
    return ccHSVValue{h, s, hi - 1.f, true, true};
}

class ImagePopup : public Popup {
protected:
    LevelEditorLayer* m_editor = nullptr;
    async::TaskHolder<Result<std::optional<asp::fs::Path>>> m_pick;
    std::vector<unsigned char> m_rgba;
    int m_w = 0, m_h = 0;
    std::vector<unsigned char> m_frames;
    int m_frame = 0, m_frameCount = 0;
    int m_res = 3, m_levels = 2, m_size = 2;
    bool m_removeBg = false;
    std::vector<Run> m_runs;
    int m_outW = 0, m_outH = 0;
    CCDrawNode* m_preview = nullptr;
    CCLabelBMFont* m_labels[4] = {};
    CCLabelBMFont* m_info = nullptr;
    ButtonSprite* m_bgSprite = nullptr;

    CCMenuItemSpriteExtra* addButton(char const* text, CCPoint pos, int tag,
                                     SEL_MenuHandler handler, char const* bg, float scale) {
        auto spr = ButtonSprite::create(text, "bigFont.fnt", bg, .7f);
        spr->setScale(scale);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, handler);
        btn->setPosition(pos);
        btn->setTag(tag);
        m_buttonMenu->addChild(btn);
        return btn;
    }

    bool init(LevelEditorLayer* editor) {
        if (!Popup::init(400.f, 260.f)) return false;
        m_editor = editor;
        this->setTitle("Imagen a Objetos");

        auto box = CCLayerColor::create({0, 0, 0, 110}, 170.f, 150.f);
        box->setPosition({20.f, 62.f});
        m_mainLayer->addChild(box);
        m_preview = CCDrawNode::create();
        m_preview->setPosition({105.f, 137.f});
        m_mainLayer->addChild(m_preview, 1);

        char const* names[4] = {"Resolucion", "Colores", "Tam. pixel", "Fotograma GIF"};
        for (int i = 0; i < 4; i++) {
            float y = 200.f - i * 34.f;
            auto name = CCLabelBMFont::create(names[i], "goldFont.fnt");
            name->setScale(.5f);
            name->setPosition({290.f, y + 11.f});
            m_mainLayer->addChild(name);
            m_labels[i] = CCLabelBMFont::create("", "bigFont.fnt");
            m_labels[i]->setScale(.45f);
            m_labels[i]->setPosition({290.f, y - 6.f});
            m_mainLayer->addChild(m_labels[i]);
            addButton("-", {230.f, y}, i * 2, menu_selector(ImagePopup::onChange), "GJ_button_06.png", .7f);
            addButton("+", {350.f, y}, i * 2 + 1, menu_selector(ImagePopup::onChange), "GJ_button_01.png", .7f);
        }

        m_bgSprite = ButtonSprite::create("Fondo: dejar", "bigFont.fnt", "GJ_button_04.png", .7f);
        m_bgSprite->setScale(.65f);
        auto bgBtn = CCMenuItemSpriteExtra::create(m_bgSprite, this, menu_selector(ImagePopup::onBg));
        bgBtn->setPosition({290.f, 68.f});
        m_buttonMenu->addChild(bgBtn);

        m_info = CCLabelBMFont::create("Elige una imagen o GIF", "chatFont.fnt");
        m_info->setScale(.6f);
        m_info->setPosition({200.f, 48.f});
        m_mainLayer->addChild(m_info);

        addButton("Elegir archivo", {115.f, 24.f}, 0, menu_selector(ImagePopup::onPick), "GJ_button_02.png", .75f);
        addButton("Importar", {285.f, 24.f}, 0, menu_selector(ImagePopup::onImport), "GJ_button_01.png", .75f);
        this->refresh();
        return true;
    }

    void refresh() {
        m_labels[0]->setString(fmt::format("{}", RES[m_res]).c_str());
        m_labels[1]->setString(fmt::format("{}", LEVELS[m_levels]).c_str());
        m_labels[2]->setString(fmt::format("{}", SIZES[m_size]).c_str());
        m_labels[3]->setString(m_frameCount > 0
            ? fmt::format("{}/{}", m_frame + 1, m_frameCount).c_str() : "-");
        m_bgSprite->setString(m_removeBg ? "Fondo: quitar" : "Fondo: dejar");
        m_preview->clear();
        m_runs.clear();
        if (m_rgba.empty()) return;

        float shrink = std::min(1.f, static_cast<float>(RES[m_res]) / std::max(m_w, m_h));
        m_outW = std::max(1, static_cast<int>(m_w * shrink));
        m_outH = std::max(1, static_cast<int>(m_h * shrink));
        int levels = LEVELS[m_levels] - 1;
        auto quant = [levels](unsigned char v) {
            int step = (v * levels + 127) / 255;
            return static_cast<GLubyte>(step * 255 / levels);
        };

        unsigned char const* bg = m_rgba.data();
        for (int y = 0; y < m_outH; y++) {
            bool open = false;
            for (int x = 0; x < m_outW; x++) {
                int sx = x * m_w / m_outW, sy = y * m_h / m_outH;
                auto p = &m_rgba[(sy * m_w + sx) * 4];
                bool skip = p[3] < 128;
                if (m_removeBg && std::abs(p[0] - bg[0]) + std::abs(p[1] - bg[1])
                    + std::abs(p[2] - bg[2]) < 40) skip = true;
                if (skip) { open = false; continue; }
                ccColor3B c = {quant(p[0]), quant(p[1]), quant(p[2])};
                if (open && same(m_runs.back().color, c)) m_runs.back().len++;
                else { m_runs.push_back({x, y, 1, c}); open = true; }
            }
        }

        float px = std::min(160.f / m_outW, 140.f / m_outH);
        float left = -m_outW * px / 2, top = m_outH * px / 2;
        for (auto& r : m_runs) {
            float x0 = left + r.x * px, x1 = x0 + r.len * px;
            float y1 = top - r.y * px, y0 = y1 - px;
            CCPoint v[4] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
            auto col = ccc4FFromccc3B(r.color);
            m_preview->drawPolygon(v, 4, col, 0.f, col);
        }
        m_info->setString(fmt::format("{} x {} - {} objetos", m_outW, m_outH, m_runs.size()).c_str());
    }

    void onChange(CCObject* sender) {
        int tag = sender->getTag();
        int dir = tag % 2 ? 1 : -1;
        if (tag / 2 == 0) m_res = std::clamp(m_res + dir, 0, 9);
        else if (tag / 2 == 1) m_levels = std::clamp(m_levels + dir, 0, 5);
        else if (tag / 2 == 2) m_size = std::clamp(m_size + dir, 0, 4);
        else if (m_frameCount > 1) {
            m_frame = (m_frame + dir + m_frameCount) % m_frameCount;
            this->useFrame();
        }
        this->refresh();
    }

    void onBg(CCObject*) {
        m_removeBg = !m_removeBg;
        this->refresh();
    }

    void load(asp::fs::Path const& path) {
        auto read = file::readBinary(path.string());
        if (!read) return m_info->setString("No pude leer el archivo");
        auto data = read.unwrap();
        int len = static_cast<int>(data.size());
        int w = 0, h = 0, count = 1, channels = 0;
        unsigned char* pixels = nullptr;
        bool gif = len > 4 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F';
        if (gif) {
            int* delays = nullptr;
            pixels = stbi_load_gif_from_memory(data.data(), len, &delays, &w, &h, &count, &channels, 4);
            if (delays) stbi_image_free(delays);
        } else {
            pixels = stbi_load_from_memory(data.data(), len, &w, &h, &channels, 4);
        }
        if (!pixels) return m_info->setString("Formato no soportado");
        m_w = w;
        m_h = h;
        m_frame = 0;
        m_frameCount = count;
        m_frames.assign(pixels, pixels + static_cast<size_t>(w) * h * 4 * count);
        stbi_image_free(pixels);
        this->useFrame();
        this->refresh();
    }

    void useFrame() {
        size_t size = static_cast<size_t>(m_w) * m_h * 4;
        auto start = m_frames.begin() + size * m_frame;
        m_rgba.assign(start, start + size);
    }

    void onPick(CCObject*) {
        m_pick.spawn(
            file::pick(file::PickMode::OpenFile, {}),
            [this](Result<std::optional<asp::fs::Path>> result) {
                if (!result) return;
                auto opt = result.unwrap();
                if (opt) this->load(opt.value());
            }
        );
    }

    void onImport(CCObject*) {
        if (m_runs.empty()) return m_info->setString("Primero elige una imagen");
        auto win = CCDirector::get()->getWinSize();
        auto center = m_editor->m_objectLayer->convertToNodeSpace({win.width / 2, win.height / 2});
        float px = SIZES[m_size];
        float left = center.x - m_outW * px / 2, top = center.y + m_outH * px / 2;
        for (auto& r : m_runs) {
            CCPoint pos = {left + (r.x + r.len / 2.f) * px, top - (r.y + .5f) * px};
            auto obj = m_editor->createObject(211, pos, true);
            if (!obj) continue;
            obj->updateCustomScaleX(r.len * px / 30.f);
            obj->updateCustomScaleY(px / 30.f);
            obj->m_isNoTouch = true;
            if (obj->m_baseColor) {
                obj->m_baseColor->m_colorID = 1011;
                obj->m_baseColor->m_hsv = toHSV(r.color);
            }
        }
        Notification::create(fmt::format("{} objetos creados", m_runs.size()),
            NotificationIcon::Success)->show();
        this->onClose(nullptr);
    }

public:
    static ImagePopup* create(LevelEditorLayer* editor) {
        auto ret = new ImagePopup();
        if (ret->init(editor)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(ImageEditorUI, EditorUI) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorUI::init(editor)) return false;
        // Se agrega despues de los demas mods para quedar al final
        queueInMainThread([self = Ref<EditorUI>(this)] {
            static_cast<ImageEditorUI*>(self.data())->addImageButton();
        });
        return true;
    }

    void addImageButton() {
        if (!m_editButtonBar) return;
        auto spr = CCSprite::create("img-button.png"_spr);
        if (!spr) return;
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(ImageEditorUI::onImage));
        m_editButtonBar->m_buttonArray->addObject(btn);
        auto gm = GameManager::get();
        m_editButtonBar->reloadItems(gm->getIntGameVariable("0049"), gm->getIntGameVariable("0050"));
    }

    void onImage(CCObject*) {
        ImagePopup::create(m_editorLayer)->show();
    }
};
