#pragma once
// Self-contained RAGE RBF0 v1 binary XML decoder, DOM patcher, and encoder for Saviour Schnapps.
// 1. Splices a native Settings-style 4-tab bar (LB + 4 slanted uiTrapezoid shards + RB) and
//    native uiScreenHotkeyBehavior ScriptEventOp handlers (channel SAVIOUR_SCHNAPPS) into SCRN_SaveLoadGame.
// 2. Splices two clean native menu rows into SCRN_PauseMenu:
//      - STACK_Navigation_Root_Index    -> PREFAB_List_Item_SSExit        ("Save & Exit (Saviour Schnapps)", with Quit icon)
//      - STACK_Navigation_SaveGame_Index-> PREFAB_List_Item_SSCheckpoints ("Checkpoints", pure text alongside Save/Load/New Game)

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ss::rbf0 {

enum class Kind : uint8_t {
    Struct = 0x00,
    Int = 0x10,
    Bool = 0x20,
    Double = 0x40,
    Vec3 = 0x50,
    String = 0x60,
    Bytes = 0xFD,
};

struct Node;

struct Item {
    Kind kind = Kind::Struct;
    std::string name;
    int64_t i64 = 0;
    double f64 = 0.0;
    double vec3[3]{};
    bool bval = false;
    std::string str;       // String UTF-8 or Bytes raw payload (including NUL when present)
    std::vector<Node> sub; // single element when kind == Kind::Struct
};

struct Node {
    std::string name;
    std::vector<Item> attrs; // emitted first; count == pending attribute header
    std::vector<Item> kids;  // child structs, scalar elements, and raw bytes
};

inline Item makeAttrStr(std::string name, std::string val) {
    Item it;
    it.kind = Kind::String;
    it.name = std::move(name);
    it.str = std::move(val);
    return it;
}

inline Item makeInt(std::string name, int64_t v) {
    Item it;
    it.kind = Kind::Int;
    it.name = std::move(name);
    it.i64 = v;
    return it;
}

inline Item makeDouble(std::string name, double v) {
    Item it;
    it.kind = Kind::Double;
    it.name = std::move(name);
    it.f64 = v;
    return it;
}

inline Item makeBool(std::string name, bool v) {
    Item it;
    it.kind = Kind::Bool;
    it.name = std::move(name);
    it.bval = v;
    return it;
}

inline Item makeBytes(std::string_view asciiWithNul) {
    Item it;
    it.kind = Kind::Bytes;
    it.str.assign(asciiWithNul.data(), asciiWithNul.size());
    it.str.push_back('\0');
    return it;
}

inline Item makeStruct(Node n) {
    Item it;
    it.kind = Kind::Struct;
    it.name = n.name;
    it.sub.push_back(std::move(n));
    return it;
}

inline Item makeTextElem(std::string tag, std::string_view text) {
    Node n;
    n.name = std::move(tag);
    n.kids.push_back(makeBytes(text));
    return makeStruct(std::move(n));
}

inline std::string nodeChildText(const Node &n, std::string_view tag) {
    for (const auto &k : n.kids) {
        if (k.kind == Kind::Struct && k.name == tag && !k.sub.empty()) {
            for (const auto &c : k.sub[0].kids) {
                if (c.kind == Kind::Bytes) {
                    std::string s = c.str;
                    while (!s.empty() && s.back() == '\0')
                        s.pop_back();
                    return s;
                }
            }
        }
    }
    return {};
}

inline std::string nodeAttrStr(const Node &n, std::string_view attrName) {
    for (const auto &a : n.attrs)
        if (a.kind == Kind::String && a.name == attrName)
            return a.str;
    return {};
}

inline Node *findDirectStruct(Node &n, std::string_view tag) {
    for (auto &k : n.kids)
        if (k.kind == Kind::Struct && k.name == tag && !k.sub.empty())
            return &k.sub[0];
    return nullptr;
}

inline void setDirectTextElem(Node &n, std::string_view tag, std::string_view text) {
    for (auto &k : n.kids) {
        if (k.kind == Kind::Struct && k.name == tag && !k.sub.empty()) {
            k.sub[0].kids.clear();
            k.sub[0].kids.push_back(makeBytes(text));
            return;
        }
    }
    n.kids.push_back(makeTextElem(std::string(tag), text));
}

inline void eraseDirectChild(Node &n, std::string_view tag) {
    for (auto it = n.kids.begin(); it != n.kids.end();) {
        if (it->name == tag)
            it = n.kids.erase(it);
        else
            ++it;
    }
}

class Reader {
  public:
    Reader(const uint8_t *p, size_t n) : p_(p), n_(n) {}

    bool need(size_t k) const { return k <= n_ && pos_ <= n_ - k; }
    size_t pos() const { return pos_; }
    size_t size() const { return n_; }

    bool u8(uint8_t &v) {
        if (!need(1))
            return false;
        v = p_[pos_++];
        return true;
    }
    bool u16(uint16_t &v) {
        if (!need(2))
            return false;
        std::memcpy(&v, p_ + pos_, 2);
        pos_ += 2;
        return true;
    }
    bool i32(int32_t &v) {
        if (!need(4))
            return false;
        std::memcpy(&v, p_ + pos_, 4);
        pos_ += 4;
        return true;
    }
    bool i64(int64_t &v) {
        if (!need(8))
            return false;
        std::memcpy(&v, p_ + pos_, 8);
        pos_ += 8;
        return true;
    }
    bool f64(double &v) {
        if (!need(8))
            return false;
        std::memcpy(&v, p_ + pos_, 8);
        pos_ += 8;
        return true;
    }
    bool strLen16(std::string &s, size_t limit = 65536) {
        uint16_t len = 0;
        if (!u16(len) || len > limit || !need(len))
            return false;
        s.assign(reinterpret_cast<const char *>(p_ + pos_), len);
        pos_ += len;
        return true;
    }
    bool raw(size_t len, std::string &out) {
        if (len > (4u << 20) || !need(len))
            return false;
        out.assign(reinterpret_cast<const char *>(p_ + pos_), len);
        pos_ += len;
        return true;
    }
    bool matchMagic() {
        if (!need(10))
            return false;
        if (p_[0] != 'R' || p_[1] != 'B' || p_[2] != 'F' || p_[3] != '0' || p_[4] != 0xFB || p_[5] != 0xFF)
            return false;
        pos_ = 6;
        uint16_t ver = 0, flags = 0;
        return u16(ver) && u16(flags) && ver == 1 && flags == 0;
    }

  private:
    const uint8_t *p_;
    size_t n_;
    size_t pos_ = 0;
};

inline bool decodeV1(const uint8_t *buf, size_t size, Node &rootOut) {
    if (!buf || size < 16 || size > (8u << 20))
        return false;
    Reader r(buf, size);
    if (!r.matchMagic())
        return false;

    std::string rootName;
    if (!r.strLen16(rootName, 4096))
        return false;
    uint16_t x1 = 0, x2 = 0, rootPending = 0;
    if (!r.u16(x1) || !r.u16(x2) || !r.u16(rootPending) || x1 != 0 || x2 != 0)
        return false;

    std::vector<std::string> desc;
    desc.reserve(256);
    desc.push_back(rootName);

    struct Frame {
        Node node;
        uint16_t pending = 0;
    };
    std::vector<Frame> stack;
    stack.reserve(32);
    stack.push_back(Frame{Node{rootName, {}, {}}, rootPending});

    while (r.pos() < r.size()) {
        uint8_t idx = 0;
        if (!r.u8(idx))
            return false;
        if (idx == 0xFF) {
            uint8_t close2 = 0;
            if (!r.u8(close2) || close2 != 0xFF)
                return false;
            if (stack.empty() || stack.back().pending != 0)
                return false;
            Frame done = std::move(stack.back());
            stack.pop_back();
            if (stack.empty()) {
                while (r.pos() < r.size()) {
                    uint8_t pad = 0;
                    if (!r.u8(pad) || pad != 0xFF)
                        return false;
                }
                rootOut = std::move(done.node);
                return true;
            }
            if (stack.back().pending > 0)
                --stack.back().pending;
            stack.back().node.kids.push_back(makeStruct(std::move(done.node)));
            continue;
        }
        if (idx == 0xFD) {
            uint8_t mark = 0;
            int32_t len = 0;
            if (!r.u8(mark) || mark != 0xFF || !r.i32(len) || len < 0 || stack.empty())
                return false;
            Item bytesItem;
            bytesItem.kind = Kind::Bytes;
            if (!r.raw(size_t(len), bytesItem.str))
                return false;
            stack.back().node.kids.push_back(std::move(bytesItem));
            continue;
        }

        uint8_t dtype = 0;
        if (!r.u8(dtype))
            return false;
        std::string name;
        if (idx == desc.size()) {
            if (desc.size() >= 253 || !r.strLen16(name, 4096))
                return false;
            desc.push_back(name);
        } else if (idx < desc.size()) {
            name = desc[idx];
        } else {
            return false;
        }

        if (dtype == 0x00) {
            uint16_t a = 0, b = 0, pend = 0;
            if (!r.u16(a) || !r.u16(b) || !r.u16(pend) || a != 0 || b != 0 || stack.size() >= 128)
                return false;
            stack.push_back(Frame{Node{std::move(name), {}, {}}, pend});
            continue;
        }

        if (stack.empty())
            return false;
        Item it;
        it.name = std::move(name);
        if (dtype == 0x10) {
            it.kind = Kind::Int;
            if (!r.i64(it.i64))
                return false;
        } else if (dtype == 0x20 || dtype == 0x30) {
            it.kind = Kind::Bool;
            it.bval = (dtype == 0x20);
        } else if (dtype == 0x40) {
            it.kind = Kind::Double;
            if (!r.f64(it.f64))
                return false;
        } else if (dtype == 0x50) {
            it.kind = Kind::Vec3;
            if (!r.f64(it.vec3[0]) || !r.f64(it.vec3[1]) || !r.f64(it.vec3[2]))
                return false;
        } else if (dtype == 0x60) {
            it.kind = Kind::String;
            if (!r.strLen16(it.str, 65536))
                return false;
        } else {
            return false;
        }

        if (stack.back().pending > 0) {
            --stack.back().pending;
            stack.back().node.attrs.push_back(std::move(it));
        } else {
            stack.back().node.kids.push_back(std::move(it));
        }
    }
    return false;
}

class Writer {
  public:
    std::vector<uint8_t> out;

    void u8(uint8_t v) { out.push_back(v); }
    void u16(uint16_t v) {
        uint8_t b[2];
        std::memcpy(b, &v, 2);
        out.insert(out.end(), b, b + 2);
    }
    void i32(int32_t v) {
        uint8_t b[4];
        std::memcpy(b, &v, 4);
        out.insert(out.end(), b, b + 4);
    }
    void i64(int64_t v) {
        uint8_t b[8];
        std::memcpy(b, &v, 8);
        out.insert(out.end(), b, b + 8);
    }
    void f64(double v) {
        uint8_t b[8];
        std::memcpy(b, &v, 8);
        out.insert(out.end(), b, b + 8);
    }
    void strLen16(std::string_view s) {
        u16(uint16_t(s.size()));
        out.insert(out.end(), s.begin(), s.end());
    }

    bool writeDescriptor(const std::string &name, uint8_t dtype) {
        auto it = descMap_.find(name);
        if (it != descMap_.end()) {
            u8(it->second);
            u8(dtype);
            return true;
        }
        if (nextDesc_ >= 253)
            return false;
        uint8_t id = uint8_t(nextDesc_++);
        descMap_.emplace(name, id);
        u8(id);
        u8(dtype);
        strLen16(name);
        return true;
    }

    bool writeScalar(const Item &it) {
        switch (it.kind) {
        case Kind::Int:
            if (!writeDescriptor(it.name, 0x10))
                return false;
            i64(it.i64);
            return true;
        case Kind::Bool:
            return writeDescriptor(it.name, it.bval ? 0x20 : 0x30);
        case Kind::Double:
            if (!writeDescriptor(it.name, 0x40))
                return false;
            f64(it.f64);
            return true;
        case Kind::Vec3:
            if (!writeDescriptor(it.name, 0x50))
                return false;
            f64(it.vec3[0]);
            f64(it.vec3[1]);
            f64(it.vec3[2]);
            return true;
        case Kind::String:
            if (it.str.size() > 65535 || !writeDescriptor(it.name, 0x60))
                return false;
            strLen16(it.str);
            return true;
        default:
            return false;
        }
    }

    bool writeNodeBody(const Node &n) {
        if (n.attrs.size() > 65535)
            return false;
        u16(0);
        u16(0);
        u16(uint16_t(n.attrs.size()));
        for (const auto &a : n.attrs)
            if (!writeScalar(a))
                return false;
        for (const auto &k : n.kids) {
            if (k.kind == Kind::Bytes) {
                u8(0xFD);
                u8(0xFF);
                i32(int32_t(k.str.size()));
                out.insert(out.end(), k.str.begin(), k.str.end());
            } else if (k.kind == Kind::Struct) {
                if (k.sub.empty() || !writeDescriptor(k.sub[0].name, 0x00))
                    return false;
                if (!writeNodeBody(k.sub[0]))
                    return false;
            } else {
                if (!writeScalar(k))
                    return false;
            }
        }
        u8(0xFF);
        u8(0xFF);
        return true;
    }

    bool encode(const Node &root) {
        out.clear();
        out.reserve(65536);
        descMap_.clear();
        nextDesc_ = 0;

        static constexpr uint8_t kHead[10] = {'R', 'B', 'F', '0', 0xFB, 0xFF, 0x01, 0x00, 0x00, 0x00};
        out.insert(out.end(), kHead, kHead + sizeof(kHead));
        descMap_.emplace(root.name, uint8_t(0));
        nextDesc_ = 1;
        strLen16(root.name);
        return writeNodeBody(root);
    }

  private:
    std::unordered_map<std::string, uint8_t> descMap_;
    unsigned nextDesc_ = 0;
};

// ---- Helpers to build native Settings-style TabBar & ScriptEventOp Hotkey nodes ----

inline Item makeLayoutParams(std::string_view wMode, std::string_view hMode, std::string_view hAlign,
                             std::string_view vAlign, double maxWidth = 0.0) {
    Node n;
    n.name = "LayoutParams";
    if (maxWidth > 0.0)
        n.kids.push_back(makeDouble("maxWidth", maxWidth));
    n.kids.push_back(makeTextElem("widthContentMode", wMode));
    n.kids.push_back(makeTextElem("heightContentMode", hMode));
    n.kids.push_back(makeTextElem("horizontalAlignment", hAlign));
    n.kids.push_back(makeTextElem("verticalAlignment", vAlign));
    return makeStruct(std::move(n));
}

inline Item makeSpriteBehaviorSet() {
    Node beh;
    beh.name = "Item";
    beh.attrs.push_back(makeAttrStr("type", "rage__fwuiDisplayObjectBehavior"));
    beh.kids.push_back(makeTextElem("SymbolName", "flash.display.Sprite"));

    Node list;
    list.name = "Behaviors";
    list.kids.push_back(makeStruct(std::move(beh)));

    Node set;
    set.name = "BehaviorSet";
    set.kids.push_back(makeStruct(std::move(list)));
    return makeStruct(std::move(set));
}

inline Item makeGridChildParams(int col = -1, int row = -1, int colSpan = -1) {
    Node n;
    n.name = "DependencyLayoutParams";
    n.attrs.push_back(makeAttrStr("type", "rage__GridChildParams"));
    if (col >= 0)
        n.kids.push_back(makeInt("column", col));
    if (row >= 0)
        n.kids.push_back(makeInt("row", row));
    if (colSpan >= 0)
        n.kids.push_back(makeInt("columnSpan", colSpan));
    return makeStruct(std::move(n));
}

inline Item makeGridDimAuto() {
    Node n;
    n.name = "Item";
    n.kids.push_back(makeTextElem("type", "SIZING_TYPE_AUTO"));
    return makeStruct(std::move(n));
}

inline Item makeGridDimPixel(double px) {
    Node n;
    n.name = "Item";
    n.kids.push_back(makeDouble("size", px));
    n.kids.push_back(makeTextElem("type", "SIZING_TYPE_PIXEL"));
    return makeStruct(std::move(n));
}

inline Item makeGridDimStar() {
    Node n;
    n.name = "Item";
    return makeStruct(std::move(n));
}

inline Item makeScriptEventOp(std::string_view channel, std::string_view hashParam = {}) {
    Node op;
    op.name = "ScriptEventOp";
    op.kids.push_back(makeTextElem("EventChannel", channel));
    if (!hashParam.empty())
        op.kids.push_back(makeTextElem("HashParameter", hashParam));
    return makeStruct(std::move(op));
}

inline Item makeHotkeyBehavior(std::string_view name, std::string_view message, std::string_view channel,
                               std::string_view hashParam, std::string_view hintText = {},
                               bool hintVisible = true) {
    Node h;
    h.name = "Item";
    h.attrs.push_back(makeAttrStr("type", "uiScreenHotkeyBehavior"));
    if (!name.empty())
        h.kids.push_back(makeTextElem("Name", name));
    h.kids.push_back(makeScriptEventOp(channel, hashParam));
    if (!hintText.empty())
        h.kids.push_back(makeTextElem("HintText", hintText));
    if (!hintVisible)
        h.kids.push_back(makeBool("HintVisible", false));
    h.kids.push_back(makeTextElem("Message", message));
    return makeStruct(std::move(h));
}

inline Item makeTrapezoid(std::string_view name, std::string_view style, double angL, double angR, bool visible) {
    Node t;
    t.name = "Item";
    t.attrs.push_back(makeAttrStr("type", "uiTrapezoid"));
    t.kids.push_back(makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_STRETCH", "VALIGN_STRETCH"));
    t.kids.push_back(makeGridChildParams(-1, -1, 3));
    t.kids.push_back(makeTextElem("Style", style));
    t.kids.push_back(makeTextElem("Name", name));
    if (!visible)
        t.kids.push_back(makeBool("Visible", false));
    t.kids.push_back(makeDouble("AngleLeft", angL));
    t.kids.push_back(makeDouble("AngleRight", angR));
    return makeStruct(std::move(t));
}

inline Item makeTabText(std::string_view name, std::string_view labelKey, std::string_view color, bool visible) {
    Node t;
    t.name = "Item";
    t.attrs.push_back(makeAttrStr("type", "UIText"));
    t.kids.push_back(
        makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_LEFT", "VALIGN_CENTER", 620.0));
    t.kids.push_back(makeGridChildParams(1, -1, -1));
    t.kids.push_back(makeTextElem("Style", "NAVIGATION_CONTROL_TEXT_OFF_ENABLED"));
    t.kids.push_back(makeTextElem("Name", name));
    t.kids.push_back(makeTextElem("Color", color));
    if (!visible)
        t.kids.push_back(makeBool("Visible", false));
    t.kids.push_back(makeTextElem("Text", labelKey));
    t.kids.push_back(makeTextElem("TruncationType", "ELLIPSIS"));
    return makeStruct(std::move(t));
}

inline Item makeTabShard(int idx, bool forReplay) {
    static constexpr const char *kOffKeys[4] = {"SS_TAB_0_OFF", "SS_TAB_1_OFF", "SS_TAB_2_OFF", "SS_TAB_3_OFF"};
    static constexpr const char *kOnKeys[4] = {"SS_TAB_0_ON", "SS_TAB_1_ON", "SS_TAB_2_ON", "SS_TAB_3_ON"};
    static constexpr const char *kROffKeys[4] = {"SS_RTAB_0_OFF", "SS_RTAB_1_OFF", "SS_RTAB_2_OFF", "SS_RTAB_3_OFF"};
    static constexpr const char *kROnKeys[4] = {"SS_RTAB_0_ON", "SS_RTAB_1_ON", "SS_RTAB_2_ON", "SS_RTAB_3_ON"};
    static constexpr const char *kNames[4] = {"SS_SHARD_0", "SS_SHARD_1", "SS_SHARD_2", "SS_SHARD_3"};

    const double angL = (idx == 0) ? 90.0 : 83.0;
    const double angR = (idx == 3) ? 90.0 : 97.0;
    const bool active = (idx == 0);

    Node panKids;
    panKids.name = "Children";
    panKids.kids.push_back(makeTrapezoid("TRP_Shard_Unselected", "NAVIGATION_CONTROL_OFF_ENABLED", angL, angR, !active));
    panKids.kids.push_back(makeTrapezoid("TRP_Shard", "NAVIGATION_CONTROL_ON_ENABLED", angL, angR, active));

    Node pan;
    pan.name = "Item";
    pan.attrs.push_back(makeAttrStr("type", "rage__fwuiPanel"));
    pan.kids.push_back(makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_STRETCH", "VALIGN_STRETCH"));
    pan.kids.push_back(makeSpriteBehaviorSet());
    pan.kids.push_back(makeGridChildParams(-1, -1, 3));
    pan.kids.push_back(makeTextElem("Name", "PAN_Shard_Container"));
    pan.kids.push_back(makeStruct(std::move(panKids)));

    Node cols;
    cols.name = "columns";
    cols.kids.push_back(makeGridDimPixel(32.0));
    cols.kids.push_back(makeGridDimAuto());
    cols.kids.push_back(makeGridDimPixel(32.0));

    Node rows;
    rows.name = "rows";
    rows.kids.push_back(makeGridDimStar());

    Node gridParams;
    gridParams.name = "SpecializedLayoutParams";
    gridParams.attrs.push_back(makeAttrStr("type", "rage__GridParams"));
    gridParams.kids.push_back(makeStruct(std::move(cols)));
    gridParams.kids.push_back(makeStruct(std::move(rows)));

    Node shardKids;
    shardKids.name = "Children";
    shardKids.kids.push_back(makeStruct(std::move(pan)));
    shardKids.kids.push_back(
        makeTabText("TXT_Label_Off", forReplay ? kROffKeys[idx] : kOffKeys[idx], "COLOR_TEXT_LIGHT_EMPHASIS_XHIGH",
                    !active));
    shardKids.kids.push_back(makeTabText("TXT_Label_On", forReplay ? kROnKeys[idx] : kOnKeys[idx],
                                         "COLOR_TEXT_DARK_EMPHASIS_XHIGH", active));

    Node shard;
    shard.name = "Item";
    shard.attrs.push_back(makeAttrStr("type", "rage__fwuiGrid"));
    shard.kids.push_back(
        makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_LEFT", "VALIGN_STRETCH"));
    shard.kids.push_back(makeStruct(std::move(gridParams)));
    shard.kids.push_back(makeTextElem("Name", kNames[idx]));
    shard.kids.push_back(makeStruct(std::move(shardKids)));
    return makeStruct(std::move(shard));
}

inline Item makePromptIcon(std::string_view name, std::string_view token, std::string_view hAlign, int col) {
    Node ic;
    ic.name = "Item";
    ic.attrs.push_back(makeAttrStr("type", "UIIcon"));
    ic.kids.push_back(makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", hAlign, "VALIGN_CENTER"));
    ic.kids.push_back(makeGridChildParams(col, -1, -1));
    ic.kids.push_back(makeTextElem("Style", "MENU_PROMPT_ICON_SCALE"));
    ic.kids.push_back(makeTextElem("Name", name));
    ic.kids.push_back(makeTextElem("IconToken", token));
    return makeStruct(std::move(ic));
}

inline Item makeTabGroupContainer(bool forReplay) {
    Node stackKids;
    stackKids.name = "Children";
    for (int i = 0; i < 4; ++i)
        stackKids.kids.push_back(makeTabShard(i, forReplay));

    Node stackParams;
    stackParams.name = "SpecializedLayoutParams";
    stackParams.attrs.push_back(makeAttrStr("type", "rage__StackPanelParams"));
    stackParams.kids.push_back(makeTextElem("orientation", "PANEL_ORIENT_HORIZONTAL"));

    Node stack;
    stack.name = "Item";
    stack.attrs.push_back(makeAttrStr("type", "rage__fwuiStackPanel"));
    stack.kids.push_back(
        makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_LEFT", "VALIGN_STRETCH"));
    stack.kids.push_back(makeSpriteBehaviorSet());
    stack.kids.push_back(makeStruct(std::move(stackParams)));
    stack.kids.push_back(makeTextElem("Name", "STACK_TabGroups"));
    stack.kids.push_back(makeStruct(std::move(stackKids)));

    Node svParams;
    svParams.name = "SpecializedLayoutParams";
    svParams.attrs.push_back(makeAttrStr("type", "rage__ScrollViewerParams"));
    svParams.kids.push_back(makeBool("scrollVertically", false));

    Node svKids;
    svKids.name = "Children";
    svKids.kids.push_back(makeStruct(std::move(stack)));

    Node sv;
    sv.name = "Item";
    sv.attrs.push_back(makeAttrStr("type", "rage__fwuiScrollViewer"));
    sv.kids.push_back(
        makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_LEFT", "VALIGN_STRETCH"));
    sv.kids.push_back(makeStruct(std::move(svParams)));
    sv.kids.push_back(makeGridChildParams(2, -1, -1));
    sv.kids.push_back(makeTextElem("Name", "SV_TabGroupWrapper"));
    sv.kids.push_back(makeStruct(std::move(svKids)));
    sv.kids.push_back(makeBool("EnableMasking", false));

    Node thcKids;
    thcKids.name = "Children";
    thcKids.kids.push_back(makeStruct(std::move(sv)));

    Node tabScriptOp;
    tabScriptOp.name = "ScriptEventOp";
    tabScriptOp.attrs.push_back(makeAttrStr("type", "rage__fwuiScreenInputScriptEventOperation"));
    tabScriptOp.kids.push_back(makeTextElem("EventChannel", "SAVIOUR_SCHNAPPS"));

    Node tabSel;
    tabSel.name = "TabSelection";
    tabSel.kids.push_back(makeStruct(std::move(tabScriptOp)));
    tabSel.kids.push_back(makeTextElem("Message", "rage__fwuiInputMessageItemNavigatePage"));

    Node tabItemPath;
    tabItemPath.name = "TabItemContainerPath";
    tabItemPath.kids.push_back(makeTextElem("Path", "SV_TabGroupWrapper.STACK_TabGroups"));

    Node svPath;
    svPath.name = "ScrollViewerPath";
    svPath.kids.push_back(makeTextElem("Path", "SV_TabGroupWrapper"));

    Node tcPath;
    tcPath.name = "TabControlPath";
    tcPath.kids.push_back(makeTextElem("Path", "^.^.COR_SS_TabControl"));

    Node thc;
    thc.name = "Item";
    thc.attrs.push_back(makeAttrStr("type", "rage__fwuiTabHeaderControl"));
    thc.kids.push_back(
        makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_LEFT", "VALIGN_STRETCH"));
    thc.kids.push_back(makeGridChildParams(2, -1, -1));
    thc.kids.push_back(makeTextElem("Name", "COR_TabHeaderControl"));
    thc.kids.push_back(makeStruct(std::move(thcKids)));
    thc.kids.push_back(makeStruct(std::move(tabSel)));
    thc.kids.push_back(makeStruct(std::move(tabItemPath)));
    thc.kids.push_back(makeStruct(std::move(svPath)));
    thc.kids.push_back(makeStruct(std::move(tcPath)));

    Node tgCols;
    tgCols.name = "columns";
    tgCols.kids.push_back(makeGridDimAuto());
    tgCols.kids.push_back(makeGridDimPixel(32.0));
    tgCols.kids.push_back(makeGridDimAuto());
    tgCols.kids.push_back(makeGridDimPixel(32.0));
    tgCols.kids.push_back(makeGridDimAuto());

    Node tgRows;
    tgRows.name = "rows";
    tgRows.kids.push_back(makeGridDimStar());

    Node tgParams;
    tgParams.name = "SpecializedLayoutParams";
    tgParams.attrs.push_back(makeAttrStr("type", "rage__GridParams"));
    tgParams.kids.push_back(makeStruct(std::move(tgCols)));
    tgParams.kids.push_back(makeStruct(std::move(tgRows)));

    Node tgKids;
    tgKids.name = "Children";
    tgKids.kids.push_back(makePromptIcon("ICON_left", "~INPUT_FRONTEND_LB~", "HALIGN_LEFT", -1));
    tgKids.kids.push_back(makeStruct(std::move(thc)));
    tgKids.kids.push_back(makePromptIcon("ICON_right", "~INPUT_FRONTEND_RB~", "HALIGN_RIGHT", 4));

    Node tabGroup;
    tabGroup.name = "Item";
    tabGroup.attrs.push_back(makeAttrStr("type", "rage__fwuiGrid"));
    tabGroup.kids.push_back(makeStruct(std::move(tgParams)));
    tabGroup.kids.push_back(makeTextElem("Style", "MENU_HEADER_TAB_GROUP"));
    tabGroup.kids.push_back(makeTextElem("Name", "PREFAB_TabGroup"));
    tabGroup.kids.push_back(makeStruct(std::move(tgKids)));

    // Minimal disabled TabControl target so COR_TabHeaderControl::TabControlPath binds cleanly.
    Node dummyTc;
    dummyTc.name = "Item";
    dummyTc.attrs.push_back(makeAttrStr("type", "rage__fwuiDataTabControl"));
    dummyTc.kids.push_back(
        makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_LEFT", "VALIGN_TOP"));
    dummyTc.kids.push_back(makeTextElem("Name", "COR_SS_TabControl"));
    dummyTc.kids.push_back(makeBool("Enabled", false));
    dummyTc.kids.push_back(makeBool("Visible", false));

    Node panKids;
    panKids.name = "Children";
    panKids.kids.push_back(makeStruct(std::move(tabGroup)));
    panKids.kids.push_back(makeStruct(std::move(dummyTc)));

    Node pan;
    pan.name = "Item";
    pan.attrs.push_back(makeAttrStr("type", "rage__fwuiPanel"));
    pan.kids.push_back(makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_LEFT", "VALIGN_TOP"));
    pan.kids.push_back(makeGridChildParams(-1, 2, -1));
    pan.kids.push_back(makeTextElem("Name", "PAN_TabGroupContainer"));
    pan.kids.push_back(makeStruct(std::move(panKids)));
    return makeStruct(std::move(pan));
}

inline Node *findNamedNode(Node &n, std::string_view targetName) {
    if (nodeChildText(n, "Name") == targetName)
        return &n;
    for (auto &k : n.kids)
        if (k.kind == Kind::Struct && !k.sub.empty())
            if (Node *hit = findNamedNode(k.sub[0], targetName))
                return hit;
    return nullptr;
}

inline void patchNarrationPath(Node &n) {
    static constexpr std::string_view kOld =
        "SFZ_ContentArea.VB_TopLeft.GRD_SettingsFrame.GRD_MenuHeader.TXT_MenuHeader";
    static constexpr std::string_view kNew =
        "SFZ_ContentArea.VB_TopLeft.GRD_SettingsFrame.GRD_MenuHeader.SP_Header.TXT_MenuHeader";
    for (auto &k : n.kids) {
        if (k.kind == Kind::Bytes) {
            std::string_view sv(k.str);
            bool hasNul = !sv.empty() && sv.back() == '\0';
            if (hasNul)
                sv.remove_suffix(1);
            if (sv == kOld) {
                k.str.assign(kNew.data(), kNew.size());
                if (hasNul)
                    k.str.push_back('\0');
            }
        } else if (k.kind == Kind::Struct && !k.sub.empty()) {
            patchNarrationPath(k.sub[0]);
        }
    }
}

// Injects the 4-tab slanted header AND native event-driven uiScreenHotkeyBehavior handlers into SCRN_SaveLoadGame.
// When forReplay is true, uses dedicated Replay tab label keys and rewrites TXT_MenuHeader to "Checkpoints".
inline bool injectSaveLoadEnhancements(const uint8_t *buf, size_t size, std::vector<uint8_t> &out,
                                       bool forReplay = false) {
    Node root;
    if (!decodeV1(buf, size, root))
        return false;
    if (nodeChildText(root, "Name") != "SCRN_SaveLoadGame")
        return false;

    Node *hdr = findNamedNode(root, "GRD_MenuHeader");
    if (!hdr)
        return false;
    Node *hdrKids = findDirectStruct(*hdr, "Children");
    if (!hdrKids)
        return false;

    Item breadcrumb, title;
    bool hasBreadcrumb = false, hasTitle = false;
    for (auto &k : hdrKids->kids) {
        if (k.kind != Kind::Struct || k.sub.empty())
            continue;
        std::string nm = nodeChildText(k.sub[0], "Name");
        if (nm == "PRE_Breadcrumb" && !hasBreadcrumb) {
            breadcrumb = std::move(k);
            hasBreadcrumb = true;
        } else if (nm == "TXT_MenuHeader" && !hasTitle) {
            title = std::move(k);
            hasTitle = true;
        }
    }
    if (!hasBreadcrumb || !hasTitle)
        return false;

    // 1. Update GRD_MenuHeader grid rows to match SCRN_SettingsMenu (72px header, 24px gap, * tab bar).
    if (Node *spec = findDirectStruct(*hdr, "SpecializedLayoutParams")) {
        if (Node *rows = findDirectStruct(*spec, "rows")) {
            rows->kids.clear();
            rows->kids.push_back(makeGridDimPixel(72.0));
            rows->kids.push_back(makeGridDimPixel(24.0));
            rows->kids.push_back(makeGridDimStar());
        }
    }

    // 2. Adapt PRE_Breadcrumb and TXT_MenuHeader into horizontal SP_Header.
    if (Node *lp = findDirectStruct(breadcrumb.sub[0], "LayoutParams")) {
        eraseDirectChild(*lp, "height");
        setDirectTextElem(*lp, "heightContentMode", "CONTENT_MODE_AUTO");
        setDirectTextElem(*lp, "horizontalAlignment", "HALIGN_LEFT");
        setDirectTextElem(*lp, "verticalAlignment", "VALIGN_STRETCH");
    }
    if (Node *lp = findDirectStruct(title.sub[0], "LayoutParams"))
        eraseDirectChild(*lp, "topMargin");
    eraseDirectChild(title.sub[0], "DependencyLayoutParams");
    setDirectTextElem(title.sub[0], "Style", "MENU_SUBHEADER");
    if (forReplay) {
        eraseDirectChild(title.sub[0], "BindingSet");
        eraseDirectChild(title.sub[0], "RawText");
        setDirectTextElem(title.sub[0], "Text", "SS_PAUSE_REPLAY");
    }

    Node spParams;
    spParams.name = "SpecializedLayoutParams";
    spParams.attrs.push_back(makeAttrStr("type", "rage__StackPanelParams"));
    spParams.kids.push_back(makeDouble("padding", 20.0));
    spParams.kids.push_back(makeTextElem("orientation", "PANEL_ORIENT_HORIZONTAL"));

    Node spKids;
    spKids.name = "Children";
    spKids.kids.push_back(std::move(breadcrumb));
    spKids.kids.push_back(std::move(title));

    Node spHeader;
    spHeader.name = "Item";
    spHeader.attrs.push_back(makeAttrStr("type", "rage__fwuiStackPanel"));
    spHeader.kids.push_back(
        makeLayoutParams("CONTENT_MODE_AUTO", "CONTENT_MODE_AUTO", "HALIGN_STRETCH", "VALIGN_STRETCH"));
    spHeader.kids.push_back(makeStruct(std::move(spParams)));
    spHeader.kids.push_back(makeTextElem("Name", "SP_Header"));
    spHeader.kids.push_back(makeStruct(std::move(spKids)));

    // 3. Replace GRD_MenuHeader children with [SP_Header, PAN_TabGroupContainer].
    hdrKids->kids.clear();
    hdrKids->kids.push_back(makeStruct(std::move(spHeader)));
    hdrKids->kids.push_back(makeTabGroupContainer(forReplay));

    // 4. Inject native uiScreenHotkeyBehavior handlers into SCRN_SaveLoadGame's BehaviorSet.
    //    Each action uses its own dedicated EventChannel so UiEventMgr::Post (0x01B96760) dispatches
    //    unambiguously without relying on msg[1] (which fwui fills with control/item indices).
    if (Node *behSet = findDirectStruct(root, "BehaviorSet")) {
        if (Node *behs = findDirectStruct(*behSet, "Behaviors")) {
            // LB/RB or Q/E page navigation -> posts PrevTab / NextTab on SAVIOUR_SCHNAPPS.
            behs->kids.push_back(makeHotkeyBehavior("SS_Hotkey_NavPage", "rage__fwuiInputMessageItemNavigatePage",
                                                    "SAVIOUR_SCHNAPPS", "", {}, false));
            // Y / R -> Lock / Favorite toggle with native bottom-right footer hint.
            behs->kids.push_back(makeHotkeyBehavior("SS_Hotkey_Lock", "rage__fwuiInputMessageResetDefaults",
                                                    "SS_ACT_LOCK", "", "SS_HINT_LOCK", true));
            // RS / Tab / ExtraInfo -> Sort order toggle with native bottom-right footer hint.
            behs->kids.push_back(makeHotkeyBehavior("SS_Hotkey_Sort", "uiInputMessageToggleExtraInfo",
                                                    "SS_ACT_SORT", "", "SS_HINT_SORT", true));
            behs->kids.push_back(makeHotkeyBehavior("SS_Hotkey_SortMenu", "rage__fwuiInputMessageMenuOption",
                                                    "SS_ACT_SORT", "", {}, false));
            // LT / RT secondary page nav -> quick mid-mission checkpoint save trigger.
            behs->kids.push_back(makeHotkeyBehavior("SS_Hotkey_CpSave",
                                                    "rage__fwuiInputMessageItemNavigatePageSecondary",
                                                    "SS_ACT_CP_SAVE", "", "SS_HINT_CPSAVE", true));
        }
    }

    // 5. Keep NarrateOnActivate path valid.
    patchNarrationPath(root);

    Writer w;
    if (!w.encode(root))
        return false;
    out = std::move(w.out);
    return true;
}

// Helper: rewrites the first TXT_Label inside a cloned Pause Menu row.
inline void rewritePauseRowLabel(Node &row, std::string_view newLabelKey) {
    if (Node *txt = findNamedNode(row, "TXT_Label"))
        setDirectTextElem(*txt, "Text", newLabelKey);
}

// Helper: rewrites the uiScreenSelectableBehavior ("selectable") of a cloned Pause Menu row.
inline void rewritePauseRowSelectable(Node &row, std::string_view eventChannel, std::string_view hashParam,
                                      std::string_view flowLink) {
    Node *behSet = findDirectStruct(row, "BehaviorSet");
    if (!behSet)
        return;
    Node *behs = findDirectStruct(*behSet, "Behaviors");
    if (!behs)
        return;
    for (auto &k : behs->kids) {
        if (k.kind != Kind::Struct || k.sub.empty())
            continue;
        Node &b = k.sub[0];
        if (nodeAttrStr(b, "type") != "uiScreenSelectableBehavior" || nodeChildText(b, "Name") != "selectable")
            continue;
        eraseDirectChild(b, "CodeEventOp");
        eraseDirectChild(b, "ScriptEventOp");
        eraseDirectChild(b, "FlowOp");
        b.kids.push_back(makeScriptEventOp(eventChannel, hashParam));
        if (!flowLink.empty()) {
            Node fl;
            fl.name = "FlowOp";
            fl.kids.push_back(makeTextElem("Link", flowLink));
            b.kids.push_back(makeStruct(std::move(fl)));
        }
        return;
    }
}

// Helper: sets IMG_Icon & IMG_Icon_Focused textures inside a cloned Pause Menu row directly in RBF0 DOM.
inline void rewritePauseRowIconTextures(Node &row, std::string_view normalTex, std::string_view focusedTex) {
    if (Node *img = findNamedNode(row, "IMG_Icon"))
        setDirectTextElem(*img, "Texture", normalTex);
    if (Node *imgF = findNamedNode(row, "IMG_Icon_Focused"))
        setDirectTextElem(*imgF, "Texture", focusedTex);
}

// Injects:
//   1. STACK_Navigation_Root_Index (Pause main menu): PREFAB_List_Item_SSExit ("Save & Exit", with Quit icon)
//   2. STACK_Navigation_SaveGame_Index (Game submenu alongside Save/Load/New Game):
//      PREFAB_List_Item_SSCheckpoints ("Checkpoints", pure text, PAN_Icon hidden, dedicated channel SS_OPEN_REPLAY + FlowOp to_game_load)
inline bool injectPauseMenuEntries(const uint8_t *buf, size_t size, std::vector<uint8_t> &out) {
    Node root;
    if (!decodeV1(buf, size, root))
        return false;

    bool changed = false;

    // 1. Root Pause Menu -> Save & Exit (Saviour Schnapps) row (after Settings).
    if (Node *rootStack = findNamedNode(root, "STACK_Navigation_Root_Index")) {
        if (Node *kids = findDirectStruct(*rootStack, "Children")) {
            int settingsIdx = -1;
            bool alreadyExit = false;
            for (int i = 0; i < int(kids->kids.size()); ++i) {
                const auto &k = kids->kids[size_t(i)];
                if (k.kind != Kind::Struct || k.sub.empty())
                    continue;
                std::string nm = nodeChildText(k.sub[0], "Name");
                if (nm == "PREFAB_List_Item_SSExit")
                    alreadyExit = true;
                else if (nm == "PREFAB_List_Item_Settings")
                    settingsIdx = i;
            }
            if (!alreadyExit && settingsIdx >= 0) {
                Item exitItem = kids->kids[size_t(settingsIdx)];
                Node &x = exitItem.sub[0];
                setDirectTextElem(x, "Name", "PREFAB_List_Item_SSExit");
                rewritePauseRowLabel(x, "SS_PAUSE_EXIT");
                rewritePauseRowIconTextures(x, "index_quit", "index_quit_focus");
                rewritePauseRowSelectable(x, "SS_OPEN_EXIT", "", "");
                kids->kids.insert(kids->kids.begin() + settingsIdx + 1, std::move(exitItem));
                changed = true;
            }
        }
    }

    // 2. Game Submenu (Save Game / Load Game / New Game) -> Pure-text Checkpoints row (right after Load Game).
    if (Node *gameStack = findNamedNode(root, "STACK_Navigation_SaveGame_Index")) {
        if (Node *kids = findDirectStruct(*gameStack, "Children")) {
            int loadIdx = -1;
            bool alreadyCp = false;
            for (int i = 0; i < int(kids->kids.size()); ++i) {
                const auto &k = kids->kids[size_t(i)];
                if (k.kind != Kind::Struct || k.sub.empty())
                    continue;
                std::string nm = nodeChildText(k.sub[0], "Name");
                if (nm == "PREFAB_List_Item_SSCheckpoints")
                    alreadyCp = true;
                else if (nm == "PREFAB_List_Item_Load")
                    loadIdx = i;
            }
            if (!alreadyCp && loadIdx >= 0) {
                Item cpItem = kids->kids[size_t(loadIdx)];
                Node &r = cpItem.sub[0];
                setDirectTextElem(r, "Name", "PREFAB_List_Item_SSCheckpoints");
                // Keep clickable even mid-mission (remove LoadingAvailable BindingSet).
                eraseDirectChild(r, "BindingSet");
                // Pure text row: ensure PAN_Icon remains hidden just like Save/Load/New Game.
                if (Node *iconPan = findNamedNode(r, "PAN_Icon")) {
                    eraseDirectChild(*iconPan, "Visible");
                    iconPan->kids.push_back(makeBool("Visible", false));
                }
                rewritePauseRowLabel(r, "SS_PAUSE_REPLAY");
                rewritePauseRowSelectable(r, "SS_OPEN_REPLAY", "", "to_game_load");
                kids->kids.insert(kids->kids.begin() + loadIdx + 1, std::move(cpItem));
                changed = true;
            }
        }
    }

    if (!changed)
        return false;

    Writer w;
    if (!w.encode(root))
        return false;
    out = std::move(w.out);
    return true;
}

} // namespace ss::rbf0
