// TreeFern — a cladogram editor that live-edits a JSON file (Qt 6).
//
// This program is free software: you can redistribute it and/or modify it under
// the terms of the GNU General Public License, version 3, as published by the
// Free Software Foundation. It is distributed WITHOUT ANY WARRANTY; see the
// LICENSE file for details.
//
// Architecture
//  * Model owns the Node tree and its file: every commit() is written
//    atomically, and the file is watched so external edits are reloaded.
//  * Layout gives every node a frame *relative to its parent* (origin offset +
//    complex scale/rotation). Children are ordered lightest -> heaviest, so the
//    heaviest clade is always the last (rightmost / clockwise) branch.
//  * Canvas anchors the camera to one node's on-screen frame and re-anchors to
//    a child or the parent while zooming; all other frames are derived from it,
//    so coordinates stay in pixel range and zoom depth is effectively unlimited.
//
// File format: {"root": id, "nodes": [{id, parent?, name, info, collapsed, color?, images?}, …]}
// color is an optional "#rrggbb" that the clade's subtree inherits; images are
// optional pictures for the notes, as PNG or JPEG data URLs.
// Family files ("people" and "families") open in a window of their own; see
// "genealogy view" below.

#include <QSvgGenerator>
#include <QtWidgets>
#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>
#ifdef Q_OS_UNIX
#include <sys/resource.h>
#include <unistd.h>
#endif

// ------------------------------------------------------------- config ---
constexpr double PI = 3.14159265358979323846, DEG = PI / 180;
constexpr double DEFAULT_SPREAD = 120 * DEG, DEFAULT_SHRINK = 0.68;
constexpr double ZOOM_STEP = 1.15, FAST_ZOOM_STEP = 2.0;
constexpr int ANIM_MS = 380;  // relayout animation; camera flights take twice as long
constexpr int MAX_LABELS = 400, MAX_RECENT = 10, MAX_SEARCH = 200;
constexpr int CONFIRM_DELETE_OVER = 30;  // ask before deleting more clades than this
// pictures in the notes
constexpr int IMAGE_MAX_SIDE = 1200;     // px; larger pictures are scaled down
constexpr int IMAGE_QUALITY = 85;        // JPEG quality
constexpr double PIC_AREA = 1.5;         // the picture viewer's area, as a multiple of the edit box's
constexpr qsizetype MAX_UNDO_PICTURE_BYTES = qsizetype(256) << 20;  // picture data the undo history may hold
// export
constexpr int MAX_EXPORT_SIDE = 16384;          // px
constexpr double MAX_EXPORT_PIXELS = 40e6;      // about 160 MB of image memory
constexpr int MAX_SVG_CLADES = 20000;           // larger SVGs bring most viewers to a halt
constexpr int SLOW_EXPORT_CLADES = 50000;
// labels
constexpr double LABEL_GAP = 2;              // min spacing between label boxes
constexpr int MAX_WRAP_LINES = 6;            // most lines a label may wrap onto
// disks style (nested discs)
constexpr double POLY_MARGIN = 0.96;      // usable fraction of a parent's radius
constexpr double POLY_GAP = 0.94;         // fraction of its wedge a child fills (both styles)
constexpr double POLY_ONLY_CHILD = 0.78;  // radius of a single child
constexpr double POLY_EXP = 0.68;         // wedge share = weight^POLY_EXP (both styles)
// standard style
constexpr double STD_WIDTH = 0.09;         // branch width, in units of the frame it leaves
// Labels inside nodes: every node is a disc of this radius, in its own units
// (1 = its outgoing branch), with its name fitted inside. Tune here; above
// about 0.5 a node meets its daughters.
constexpr double INSIDE_NODE = 0.3;
constexpr double INSIDE_MIN_FONT = 8, INSIDE_MAX_FONT = 400;  // px
constexpr double INSIDE_FILL = 0.88;       // fraction of a node's radius its label may reach
constexpr double STD_FAN_STEP = 15 * DEG;  // extra fan angle per child beyond two
constexpr double STD_MAX_FAN = 300 * DEG;  // fan cap (unless the spread itself is wider)
constexpr double STD_CURVE = 0.1;          // how far a branch keeps its parent's heading
constexpr double STD_WEIGHT_EXP = 0.35;    // light sisters are scaled by (w / w_max)^this
constexpr double DEFAULT_CURL = 0.35;      // -1..1, fraction of the safe fan rotation
constexpr double STD_BACK_GAP = 25 * DEG;  // keep wedges this far from the incoming stem
constexpr double STD_CLEARANCE = 0.2;      // 3+ forks: min distance between sibling subtrees, in fork units
// rectangular and circular cladograms
constexpr double CLADO_NODE = 0.3;        // node footprint, in tip spacings
constexpr double CLADO_MIN_STEP = 1.5;    // min distance between levels, in tip spacings
constexpr double RECT_ASPECT = 0.6;       // rectangular: aim for width = this * height
constexpr double CLADO_LINE = 1.6;        // branch width, px
constexpr double CLADO_TIP_R = 2.5, CLADO_NODE_R = 2;
constexpr double CLADO_TIP_FONT = 0.78;   // tip label height, as a fraction of the tip spacing on screen
constexpr int CLADO_MIN_FONT = 7, CLADO_MAX_FONT = 15;
constexpr double CLADO_FOCUS_MIN = 24;    // focusing a clade: at least this many px between tips
constexpr double CLADO_MARGIN = 300;      // px: keep subtrees this far off screen for their labels
constexpr double CHAR_EM = 0.55;          // average character width, for sizing label room before measuring
constexpr size_t MAX_CLADE_TRIES = 3000;  // clades tried for a label per frame, biggest first
constexpr double CLADO_MIN_BRANCH = 12;   // px: shorter branches get no clade label
// camera
constexpr double MIN_PX = 0.6;          // disks: cull subtrees smaller than this on screen
constexpr double FIT_MARGIN = 120;      // px left free around a fitted tree
constexpr double CAM_MAX_SCALE = 1e9;   // max anchor scale in px (zooming into a gap)
constexpr double CAM_MIN_ROOT_PX = 20;  // min on-screen size of the whole tree
constexpr double CAM_MAX_UP = 1e9;      // stop walking up past this scale (precision)

using C = std::complex<double>;
static QPointF qpt(C c) { return {c.real(), c.imag()}; }
static C cpx(QPointF p) { return {p.x(), p.y()}; }
static QString newId() { return QUuid::createUuid().toString(QUuid::Id128).left(10); }
static QString now() { return QTime::currentTime().toString("HH:mm:ss"); }

// -------------------------------------------------------------- theme ---
struct Theme {
    bool dark;
    QColor bg, fg, dim, accent, cut, labelBg, labelBgHover, link;
    double sat, val;  // saturation / value of the depth colours
};

static Theme makeTheme(bool dark) {
    if (dark)
        return {true, {14, 17, 26}, {225, 230, 240}, {130, 140, 160}, {255, 200, 80}, {255, 90, 90},
                {20, 24, 36, 190}, {28, 34, 50, 240}, {170, 200, 255}, 0.55, 0.95};
    return {false, {246, 247, 250}, {28, 32, 42}, {105, 113, 130}, {200, 120, 0}, {215, 45, 45},
            {255, 255, 255, 205}, {255, 255, 255, 245}, {40, 90, 190}, 0.70, 0.72};
}

static Theme T = makeTheme(true);

static QString colorCss(const QColor& c) { return "color:" + c.name(); }

// Plain text as HTML, its web addresses made links: anything after http:// or
// https://, anything starting www., and bare names like abc.xyz when they end
// in a common web suffix (so "e.g." or "life.json" stay text; email addresses
// too). Trailing punctuation stays outside a link, so a sentence can end with
// one; a closing bracket stays in when the link opened it, as in Wikipedia's.
static QString linkified(const QString& text, const QColor& link) {
    static const QRegularExpression url("(?:https?://|www\\.)[^\\s<>\"]+"
                                        "|(?<![@\\w.-])(?:[a-z0-9](?:[a-z0-9-]*[a-z0-9])?\\.)+(?:com|org|net|edu|gov|mil|int|info|biz|io|co|ai|app|dev|xyz|me|tv|ly|site|online|tech|wiki|blog|news|museum|science|bio|eco|earth|club|page|uk|us|ca|au|nz|ie|de|fr|es|it|nl|be|at|ch|se|no|fi|dk|is|pl|cz|pt|gr|ru|ua|eu|jp|cn|kr|in|br|mx|ar|za)(?![\\w-])(?:[/?#][^\\s<>\"]*)?",
                                        QRegularExpression::CaseInsensitiveOption);
    QString out;
    qsizetype at = 0;
    for (auto it = url.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        QString u = m.captured();
        for (;;) {
            const QChar last = u.back();
            const int k = QString(")]}").indexOf(last);
            if (k >= 0 ? u.count(QString("([{")[k]) < u.count(last) : QString(".,;:!?'\"").contains(last)) u.chop(1);
            else break;
        }
        const bool scheme = u.startsWith("http://", Qt::CaseInsensitive) || u.startsWith("https://", Qt::CaseInsensitive);
        const QString href = scheme ? u : "https://" + u;
        out += text.mid(at, m.capturedStart() - at).toHtmlEscaped();
        out += QString("<a href=\"%1\" style=\"color:%2\">%3</a>").arg(href.toHtmlEscaped(), link.name(), u.toHtmlEscaped());
        at = m.capturedStart() + u.size();
    }
    out += text.mid(at).toHtmlEscaped();
    return "<div style=\"white-space:pre-wrap\">" + out + "</div>";
}

static QColor depthColor(int d, double bright = 1.0) {
    return QColor::fromHsvF(((200 + d * 37) % 360) / 360.0, T.sat, std::min(1.0, T.val * bright));
}

static void applyPalette(const Theme& t) {
    const auto pick = [&](QColor d, QColor l) { return t.dark ? d : l; };
    const QColor window = pick({26, 31, 46}, {234, 236, 242});
    QPalette pal = qApp->style()->standardPalette();
    for (auto [role, c] : std::initializer_list<std::pair<QPalette::ColorRole, QColor>>{
             {QPalette::Window, window}, {QPalette::ToolTipBase, window},
             {QPalette::WindowText, t.fg}, {QPalette::Text, t.fg}, {QPalette::ButtonText, t.fg},
             {QPalette::ToolTipText, t.fg}, {QPalette::PlaceholderText, t.dim},
             {QPalette::Base, pick({16, 19, 30}, {255, 255, 255})},
             {QPalette::AlternateBase, pick({22, 26, 40}, {244, 245, 248})},
             {QPalette::Button, pick({45, 54, 78}, {218, 222, 231})},
             {QPalette::Highlight, pick({58, 92, 160}, {80, 120, 200})},
             {QPalette::HighlightedText, Qt::white}})
        pal.setColor(role, c);
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        pal.setColor(QPalette::Disabled, role, t.dim);
    qApp->setPalette(pal);
}

// --------------------------------------------------------- data model ---
struct Node {
    QString id, name, info;
    bool collapsed = false;
    QString color;  // "#rrggbb" or empty: inherit
    QStringList images;  // pictures for the notes, as data URLs
    std::vector<std::unique_ptr<Node>> kids;
    Node* parent = nullptr;

    static std::unique_ptr<Node> make(const QString& name, const QString& info = {}) {
        return std::unique_ptr<Node>(new Node{newId(), name, info});
    }
    Node* addChild(std::unique_ptr<Node> c) {
        c->parent = this;
        return kids.emplace_back(std::move(c)).get();
    }
    int countDesc() const {
        int n = 0;
        for (auto& k : kids) n += 1 + k->countDesc();
        return n;
    }
    int depth() const {
        int d = 0;
        for (auto p = parent; p; p = p->parent) ++d;
        return d;
    }
    bool contains(const Node* n) const {  // n is this node or one of its descendants
        for (; n; n = n->parent)
            if (n == this) return true;
        return false;
    }
    template <class F> void walk(F&& f) {  // pre-order over this subtree
        f(this);
        for (auto& k : kids) k->walk(f);
    }
};

struct Seed { QString name, info; std::vector<Seed> kids; };

static std::unique_ptr<Node> grow(const Seed& s) {
    auto n = Node::make(s.name, s.info);
    for (const Seed& k : s.kids) n->addChild(grow(k));
    return n;
}

static std::unique_ptr<Node> sampleTree() {
    return grow({"Reptiles",
        "Reptiles are an important clade of land animal, sister to modern mammals. Prior to the "
        "K-Pg Boundary Event 65 million years ago, the clade had significantly more diversity.", {
        {"Archelosauria",
         "This is the least diverse of the two basal clades of reptile, and was discovered through "
         "molecular evidence from genome sequencing, challenging the traditional belief that turtles "
         "were more closely-related to snakes than to birds. Subsequent anatomical studies have "
         "identified the presence of a sagittal crest on the supraoccipital bone and a lack of the "
         "entepicondylar foramen on the humerus as diagnostic of this clade.", {
            {"Turtles",
             "Turtles are a clade of reptile distinguished by a bony composite shell over their bodies. "
             "As with all reptiles, turtles descend from swimming, underwater vertebrates - but in the "
             "case of modern surviving turtles, their ancestors actually went back into the water, and "
             "the modern land-dwelling turtles emerged again. "},
            {"Archosauria",
             "The clade which contains modern birds and crocodilians - along with all extinct dinosaurs "
             "and pterosaurs. Diagnostic of this clade are the fenestrae behind the eyes, as well as the "
             "unique four-chambered heart design.", {
                {"Crocodilians",
                 "A clade of large, predatory, semi-aquatic reptiles. These large species are covered in "
                 "bony armor-plates and have long, flat tails and webbed feet.", {
                    {"Alligatoridae",
                     "A clade distinct for its broad snout, hidden lower teeth, and freshwater environment.", {
                        {"Alligators", "Distinct for their bony septum and cold-temperature tolerance."},
                        {"Caimans", "A clade unique for the bony ridge between the eyes and needle-like nose."}}},
                    {"Crocodiles",
                     "The clade of crocodilian most amenable to salt water thanks to specialized exchange "
                     "glands as well as an interlocking and exposed fourth-tooth."}}},
                {"Dinosaurs",
                 "The clade containing the modern birds, and also containing the most famous extinct "
                 "animals in the world thanks to books, television, and movies. Unique features of this "
                 "clade include an open hip socket and fused vertebrae in the lower back to accommodate an "
                 "upright posture.", {
                    {"Birds",
                     "The only living clade of flying reptiles, birds possess a characteristic wing with an "
                     "elongated upper arm - even in flightless species. They also lack the tails of other "
                     "theropods."}}}}}}},
        {"Lepidosaurs", "The most diverse clade of reptiles, containing the tuatara, and all lizards.", {
            {"Lizards (Squamata)",
             "The most diverse clade of lepidosaur, featuring a common \"lizard-like\" body plan and its "
             "derivatives. Unique for their paired hemipenes in male reproduction, as well as skull "
             "kinesis and skin shedding.", {
                {"Snakes",
                 "Snakes are a legless clade of lizard. They possess a highly mobile, kinetic skull; they "
                 "lack movable eyelids; and, they accommodate their paired organs sequentially in their "
                 "long, slender bodies."}}},
            {"Tuatara",
             "The sole surviving species of the ancient clade Rhynchocephalia, unique for their "
             "possession of the ancestral form of the diapsid skull, keeping intact both the upper and "
             "lower temporal bars."}}}}});
}

// Owns the tree and its backing file. Mutations go through commit(), which
// reindexes, saves, and emits treeChanged(). Functions returning QString
// return an error message, or an empty string on success.
class Model : public QObject {
    Q_OBJECT
public:
    QString path, status;

    Model() {
        auto onChange = [this] { QTimer::singleShot(150, this, &Model::checkExternal); };
        connect(&watcher_, &QFileSystemWatcher::fileChanged, this, onChange);
        connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, onChange);
    }

    static QStringList readImages(const QJsonValue& v) {
        static const QRegularExpression re("^data:image/(png|jpeg);base64,[A-Za-z0-9+/]+=*$");
        QStringList out;
        for (const auto& x : v.toArray())
            if (const QString s = x.toString(); re.match(s).hasMatch()) out << s;
        return out;
    }

    static QString readColor(const QString& c) {
        static const QRegularExpression re("^#[0-9a-fA-F]{6}$");
        return re.match(c).hasMatch() ? c.toLower() : QString();
    }

    bool isOpen() const { return root_ != nullptr; }
    Node* root() const { return root_.get(); }
    Node* find(const QString& id) const { return id.isEmpty() ? nullptr : index_.value(id); }

    QString open(const QString& p) {  // on failure the current tree stays open
        QString err;
        auto tree = parseFile(p, err);
        if (!tree) return err;
        setTree(p, std::move(tree));
        status = "Opened " + path;
        emit treeChanged();
        return {};
    }
    QString create(const QString& p, std::unique_ptr<Node> tree) {  // overwrites p
        setTree(p, std::move(tree));
        return saveAndNotify();
    }
    QString saveAs(const QString& p) {  // editing continues in the new file
        if (!root_) return "Nothing to save";
        setPath(p);
        return saveAndNotify();
    }
    QString removeSubtree(Node* n) {
        if (!n->parent) return "Cannot delete the root clade";
        detach(n);
        commit();
        return {};
    }
    QString moveSubtree(Node* n, Node* target) {  // graft n (with descendants) under target
        if (!n->parent) return "Cannot move the root clade";
        if (n->contains(target)) return "Cannot paste a clade into itself or its descendants";
        target->addChild(detach(n));
        target->collapsed = false;
        commit();
        return {};
    }
    void commit() {
        undo_.push_back(std::exchange(current_, snapshot()));
        redo_.clear();
        // Every snapshot copies the pictures, so the history also has a size budget.
        auto bytes = [this] { qsizetype b = 0; for (const Snapshot& s : undo_) b += s.bytes; return b; };
        while (undo_.size() > 200 || (undo_.size() > 1 && bytes() > MAX_UNDO_PICTURE_BYTES)) undo_.erase(undo_.begin());
        reindex();
        save();
        emit treeChanged();
    }
    QString undo() { return step(undo_, redo_, "Undone"); }
    QString redo() { return step(redo_, undo_, "Redone"); }

signals:
    void treeChanged();
    void statusChanged();

private:
    std::unique_ptr<Node> root_;
    QHash<QString, Node*> index_;
    QDateTime lastMtime_;
    QFileSystemWatcher watcher_;
    // Undo history: whole-tree snapshots. current_ is the tree as of the last commit.
    struct Snapshot { QJsonObject json; qsizetype bytes = 0; };  // bytes: the picture data it holds
    Snapshot current_;
    std::vector<Snapshot> undo_, redo_;

    Snapshot snapshot() const { return {toJson(root_.get()), pictureBytes(root_.get())}; }
    static qsizetype pictureBytes(const Node* n) {
        qsizetype b = 0;
        for (const QString& s : n->images) b += s.size();
        for (auto& k : n->kids) b += pictureBytes(k.get());
        return b;
    }

    void resetHistory() {
        current_ = snapshot();
        undo_.clear();
        redo_.clear();
    }

    QString step(std::vector<Snapshot>& from, std::vector<Snapshot>& to, const char* done) {
        if (from.empty()) return QString("Nothing to %1").arg(&from == &undo_ ? "undo" : "redo");
        QString err;
        auto tree = fromJson(from.back().json, err);
        if (!tree) return err;
        to.push_back(std::exchange(current_, from.back()));
        from.pop_back();
        root_ = std::move(tree);
        reindex();
        save();
        status = QString("%1 (%2)").arg(done, status);
        emit treeChanged();
        return {};
    }

    // Watch the file and its directory (the latter catches delete + recreate).
    void setPath(const QString& p) {
        path = QFileInfo(p).absoluteFilePath();
        for (const QStringList& old : {watcher_.files(), watcher_.directories()})
            if (!old.isEmpty()) watcher_.removePaths(old);
        if (QFile::exists(path)) watcher_.addPath(path);
        watcher_.addPath(QFileInfo(path).absolutePath());
    }

    void setTree(const QString& p, std::unique_ptr<Node> tree) {
        setPath(p);
        root_ = std::move(tree);
        reindex();
        resetHistory();
        lastMtime_ = QFileInfo(path).lastModified();
    }

    void reindex() {
        index_.clear();
        if (root_) root_->walk([this](Node* n) { index_[n->id] = n; });
    }

    static std::unique_ptr<Node> detach(Node* n) {
        auto& v = n->parent->kids;
        auto it = std::find_if(v.begin(), v.end(), [n](auto& p) { return p.get() == n; });
        std::unique_ptr<Node> up = std::move(*it);
        v.erase(it);
        up->parent = nullptr;
        return up;
    }

    // Flat format: {"root": id, "nodes": [{id, parent?, name, info, collapsed}, …]}.
    // Children keep file order. Repairs: duplicate/missing ids get fresh ones;
    // nodes whose parent is missing, or that sit on a parent cycle, are dropped.
    static std::unique_ptr<Node> fromJson(const QJsonObject& top, QString& err) {
        struct Rec { std::unique_ptr<Node> n; QString parent; };
        std::vector<Rec> recs;
        QHash<QString, size_t> byId;
        for (const auto& v : top.value("nodes").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            QString id = o.value("id").toString();
            if (id.isEmpty() || byId.contains(id)) id = newId();
            byId[id] = recs.size();
            recs.push_back({std::unique_ptr<Node>(new Node{id, o.value("name").toString("Unnamed"),
                                                           o.value("info").toString(),
                                                           o.value("collapsed").toBool(false),
                                                           readColor(o.value("color").toString()),
                                                           readImages(o.value("images"))}),
                            o.value("parent").toString()});
        }
        const QString rootId = top.value("root").toString();
        if (!byId.contains(rootId)) {
            err = "JSON error: missing or unknown \"root\"";
            return nullptr;
        }
        const size_t rootIdx = byId[rootId];

        // Keep only nodes whose parent chain reaches the root (iterative: no cycles, no recursion).
        std::vector<char> state(recs.size(), 0);  // 0 unknown, 1 visiting, 2 ok, 3 bad
        state[rootIdx] = 2;
        for (size_t i = 0; i < recs.size(); ++i) {
            std::vector<size_t> chain;
            size_t j = i;
            while (state[j] == 0) {
                state[j] = 1;
                chain.push_back(j);
                const auto it = byId.constFind(recs[j].parent);
                if (it == byId.cend()) { state[j] = 3; break; }
                j = *it;
            }
            const char verdict = state[j] == 2 ? 2 : 3;  // reached root, or hit missing/cycle/bad
            for (size_t c : chain) state[c] = verdict;
        }
        // Link in file order. Raw pointers are taken first because addChild moves ownership.
        std::vector<Node*> raw(recs.size());
        for (size_t i = 0; i < recs.size(); ++i) raw[i] = recs[i].n.get();
        std::unique_ptr<Node> root = std::move(recs[rootIdx].n);
        for (size_t i = 0; i < recs.size(); ++i)
            if (i != rootIdx && state[i] == 2) raw[byId[recs[i].parent]]->addChild(std::move(recs[i].n));
        return root;  // dropped records are freed with `recs`
    }

    static QJsonObject toJson(const Node* root) {
        QJsonArray nodes;
        std::vector<const Node*> stack{root};
        while (!stack.empty()) {  // pre-order; siblings keep their order
            const Node* n = stack.back();
            stack.pop_back();
            QJsonObject o{{"id", n->id}, {"name", n->name}, {"info", n->info}, {"collapsed", n->collapsed}};
            if (n->parent) o["parent"] = n->parent->id;
            if (!n->color.isEmpty()) o["color"] = n->color;
            if (!n->images.isEmpty()) o["images"] = QJsonArray::fromStringList(n->images);
            nodes.append(o);
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) stack.push_back(it->get());
        }
        return {{"root", root->id}, {"nodes", nodes}};
    }

    static std::unique_ptr<Node> parseFile(const QString& p, QString& err) {
        QFile f(p);
        if (!f.open(QIODevice::ReadOnly)) {
            err = "Cannot open " + p + ": " + f.errorString();
            return nullptr;
        }
        QJsonParseError pe;
        const auto doc = QJsonDocument::fromJson(f.readAll(), &pe);
        if (pe.error != QJsonParseError::NoError)
            err = QString("JSON error in %1 (offset %2): %3").arg(p).arg(pe.offset).arg(pe.errorString());
        else if (!doc.isObject())
            err = "JSON error in " + p + ": top level must be an object";
        else {
            auto tree = fromJson(doc.object(), err);
            if (!tree) err = err.replace("JSON error", "JSON error in " + p);
            return tree;
        }
        return nullptr;
    }

    bool save() {
        if (!root_ || path.isEmpty()) return false;
        const QJsonObject json = toJson(root_.get());
        QSaveFile f(path);  // atomic write-and-rename
        if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(json).toJson()) < 0 || !f.commit()) {
            status = "Cannot write " + path;
            return false;
        }
        lastMtime_ = QFileInfo(path).lastModified();
        if (!watcher_.files().contains(path)) watcher_.addPath(path);  // the rename drops the watch
        status = "Saved " + now();
        return true;
    }

    QString saveAndNotify() {
        if (!save()) return "Cannot write " + path;
        emit treeChanged();
        return {};
    }

    // Reload if the file's mtime differs from our last write; keep the old tree on parse errors.
    void checkExternal() {
        if (path.isEmpty()) return;
        if (QFile::exists(path) && !watcher_.files().contains(path)) watcher_.addPath(path);
        const QDateTime m = QFileInfo(path).lastModified();
        if (!m.isValid() || m == lastMtime_) return;
        lastMtime_ = m;
        QString err;
        if (auto tree = parseFile(path, err)) {
            root_ = std::move(tree);
            reindex();
            resetHistory();
            status = "Reloaded external change " + now();
            emit treeChanged();
        } else {
            status = err + " (kept old tree)";
            emit statusChanged();
        }
    }
};

// ------------------------------------------------------------- frames ---
// A node's frame relative to its parent's: origin o and complex scale+rotation
// z (both in parent units). dir = the direction the node grows in, in its own
// frame.
struct Local { C o{0, 0}; C z{1, 0}; double dir = -PI / 2; };
// A frame on screen: local point q maps to pixel o + z*q.
struct Frame { C o{0, 0}; C z{1, 0}; };

static Frame compose(const Frame& f, const Local& l) { return {f.o + f.z * l.o, f.z * l.z}; }
static Frame uncompose(const Frame& f, const Local& l) {
    const C pz = f.z / l.z;
    return {f.o - pz * l.o, pz};
}
static bool finiteFrame(const Frame& f) {
    for (double v : {f.o.real(), f.o.imag(), f.z.real(), f.z.imag()})
        if (!std::isfinite(v)) return false;
    return std::abs(f.z) > 0;
}
static double lerpAngle(double a, double b, double t) { return a + std::remainder(b - a, 2 * PI) * t; }
// Rotate along the shorter arc; magnitude linearly, or geometrically for camera zoom.
static C lerpZ(C a, C b, double t, bool geometric = false) {
    const double ma = std::abs(a), mb = std::abs(b);
    return std::polar(geometric ? ma * std::pow(mb / ma, t) : ma + (mb - ma) * t,
                      lerpAngle(std::arg(a), std::arg(b), t));
}
static Local lerp(const Local& a, const Local& b, double t) {
    return {a.o + (b.o - a.o) * t, lerpZ(a.z, b.z, t), lerpAngle(a.dir, b.dir, t)};
}

// ------------------------------------------------------------- layout ---
struct Layout {
    enum Style { Standard, Disks, Rectangular, Circular };

    Style style = Standard;
    double spread = DEFAULT_SPREAD;  // standard: fan angle of a fork
    double shrink = DEFAULT_SHRINK;  // standard: branch length ratio
    double curl = DEFAULT_CURL;      // standard: how far lopsided forks turn toward the heavy side
    QHash<const Node*, Local> loc;   // parent-relative frames (root: relative to the view)
    QHash<const Node*, double> ext;  // subtree radius around the node's origin, own units
    QRectF bbox;                     // whole tree, in view units
    // cladograms: tips sit at x = tipX (rectangular) or radius tipR around the
    // root (circular), tipSpacing apart; maxTipChars sizes the room for their labels
    double tipX = 0, tipR = 0, tipSpacing = 1;
    int maxTipChars = 0;
    QHash<const Node*, double> reach;  // cladograms: length of the across part of the branch into a node, where its label goes

    static QString styleName(Style s) {
        return s == Standard ? "Standard" : s == Disks ? "Disks" : s == Rectangular ? "Rectangular" : "Circular";
    }
    static bool isClado(Style s) { return s == Rectangular || s == Circular; }
    static bool hidesKids(const Node* n) { return n->collapsed || n->kids.empty(); }

    int count() const { return int(loc.size()); }
    double extent(const Node* n) const { return ext.value(n, 1.0); }
    int weight(const Node* n) const { return size_.value(n, 1); }  // clade size, ignoring collapse
    double own(const Node* n) const {  // radius of the node's own footprint, own units
        return style == Disks ? 1.0 : isClado(style) ? CLADO_NODE : INSIDE_NODE;
    }

    void compute(const Node* root) {
        loc.clear();
        ext.clear();
        reach.clear();
        size_.clear();
        leaves_.clear();
        bbox = {};
        if (!root) return;
        weigh(root);
        if (style == Standard) {
            loc[root] = Local{C(0, 0), C(0, -1), 0};  // grows upwards
            standard(root);
        } else if (isClado(style)) {
            cladogram(root);
        } else {
            loc[root] = Local{};
            disks(root);
        }
        extents(root);
        bounds(root);
    }

    // Display order: lightest first, heaviest last; ties broken by visible leaves.
    std::vector<const Node*> ordered(const Node* n) const {
        std::vector<const Node*> v;
        for (auto& k : n->kids) v.push_back(k.get());
        std::stable_sort(v.begin(), v.end(), [this](const Node* a, const Node* b) {
            return std::pair(size_.value(a), leaves_.value(a)) < std::pair(size_.value(b), leaves_.value(b));
        });
        return v;
    }

private:
    QHash<const Node*, int> size_;    // node + all descendants (ignores collapse)
    QHash<const Node*, int> leaves_;  // visible leaves (respects collapse)

    void weigh(const Node* n) {
        int s = 1, l = 0;
        for (auto& k : n->kids) {
            weigh(k.get());
            s += size_[k.get()];
            l += leaves_[k.get()];
        }
        size_[n] = s;
        leaves_[n] = hidesKids(n) ? 1 : l;
    }

    double extents(const Node* n) {
        double e = own(n);
        if (!hidesKids(n))
            for (auto& k : n->kids) {
                const Local L = loc.value(k.get());
                e = std::max(e, std::abs(L.o) + std::abs(L.z) * extents(k.get()));
            }
        return ext[n] = e;
    }

    void bounds(const Node* root) {
        double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
        auto add = [&](C c, double r) {
            x0 = std::min(x0, c.real() - r); x1 = std::max(x1, c.real() + r);
            y0 = std::min(y0, c.imag() - r); y1 = std::max(y1, c.imag() + r);
        };
        std::function<void(const Node*, const Frame&)> rec = [&](const Node* n, const Frame& f) {
            add(f.o, std::abs(f.z) * own(n));
            if (!hidesKids(n))
                for (auto& k : n->kids) rec(k.get(), compose(f, loc.value(k.get())));
        };
        const Local L = loc.value(root);
        if (style == Standard) add(L.o - L.z, 0);  // the trunk below the root
        rec(root, Frame{L.o, L.z});
        bbox = QRectF(QPointF(x0, y0), QPointF(x1, y1));
    }

    // Angle of each child's wedge: proportional to weight^POLY_EXP, summing to `total`.
    std::vector<double> wedges(const std::vector<const Node*>& kids, double total) const {
        std::vector<double> th;
        double sum = 0;
        for (const Node* k : kids) sum += th.emplace_back(std::pow(weight(k), POLY_EXP));
        for (double& t : th) t *= total / sum;
        return th;
    }

    // A subtree as seen by its parent: its bounding circle (centre c on its own
    // x axis, radius R) and the pieces covering it (its node disc plus each
    // child's bounding circle), all in its own frame.
    struct Hull { double c, R; std::vector<std::pair<C, double>> pieces; };

    // Angular range, relative to the child's axis and seen from the parent's
    // fork, covered by a child placed at distance 1 with scale s, every piece
    // grown by `pad` (parent units). Returns a full turn if a piece reaches the
    // fork or the range is too wide to pack.
    static std::pair<double, double> angularSpan(const std::vector<std::pair<C, double>>& pieces, double s, double pad) {
        double lo = 1e300, hi = -1e300;
        for (const auto& [p, r] : pieces) {
            const C q = 1.0 + s * p;
            const double d = std::abs(q), rr = s * r + pad;
            if (rr >= d * 0.999) return {-PI, PI};
            const double a = std::arg(q), h = std::asin(rr / d);
            lo = std::min(lo, a - h);
            hi = std::max(hi, a + h);
        }
        if (hi - lo >= PI) return {-PI, PI};
        return {lo, hi};
    }

    // Disks: children sit on a ring inside the parent disc, clockwise from 12
    // o'clock. Each is the largest disc inscribed in its wedge (wedges capped
    // at a half-turn), so siblings can never overlap.
    void disks(const Node* n) {
        if (hidesKids(n)) return;
        const auto kids = ordered(n);
        if (kids.size() == 1) {  // sit low, leaving room for the parent's label
            const double r = POLY_MARGIN * POLY_ONLY_CHILD;
            loc[kids[0]] = Local{C(0, POLY_MARGIN - r), C(r, 0), PI / 2};
            return disks(kids[0]);
        }
        std::vector<double> th = wedges(kids, 2 * PI);
        const size_t big = std::max_element(th.begin(), th.end()) - th.begin();
        if (th[big] > PI) {  // only one wedge can exceed a half-turn: cap it, rescale the rest
            const double rest = 2 * PI - th[big];
            for (size_t i = 0; i < th.size(); ++i) th[i] = i == big ? PI : th[i] * PI / rest;
        }
        const double rho = POLY_MARGIN / (1 + std::sin(th[big] / 2));  // biggest touches the rim
        double a = -PI / 2;
        for (size_t i = 0; i < kids.size(); ++i) {
            const double mid = a + th[i] / 2;
            loc[kids[i]] = Local{std::polar(rho, mid), C(rho * std::sin(th[i] / 2) * POLY_GAP, 0), mid};
            disks(kids[i]);
            a += th[i];
        }
    }

    // Smallest circle centred on the real axis that encloses all the circles
    // (the radius is convex in the centre, so ternary search).
    static std::pair<double, double> enclose(const std::vector<std::pair<C, double>>& cs) {
        double lo = 1e300, hi = -1e300;
        for (auto& [p, r] : cs) { lo = std::min(lo, p.real() - r); hi = std::max(hi, p.real() + r); }
        auto f = [&](double x) {
            double m = 0;
            for (auto& [p, r] : cs) m = std::max(m, std::abs(p - C(x, 0)) + r);
            return m;
        };
        for (int it = 0; it < 60; ++it) {
            const double a = lo + (hi - lo) / 3, b = hi - (hi - lo) / 3;
            if (f(a) < f(b)) hi = b; else lo = a;
        }
        const double x = (lo + hi) / 2;
        return {x, f(x)};
    }

    // Cladograms as drawn in papers. Tips are evenly spaced, one tip spacing
    // apart, in display order (so the tree is ladderised) and aligned: a node
    // sits as many levels in from the tips as its tallest subtree is deep, and
    // halfway between its first and last daughters. Rectangular: tips in a
    // column on the right. Circular: tips on a circle round the root, from 12
    // o'clock clockwise. Every frame has unit scale and no rotation, so the
    // tree is drawn in one coordinate system and frames are just offsets.
    void cladogram(const Node* root) {
        QHash<const Node*, double> pos;
        QHash<const Node*, int> height;
        int tips = 0, chars = 0;
        std::function<void(const Node*)> visit = [&](const Node* n) {
            if (hidesKids(n)) {
                height[n] = 0;
                pos[n] = tips++;
                chars = std::max(chars, int(n->name.size()) + (n->collapsed ? 8 : 0));
                return;
            }
            const auto kids = ordered(n);
            int h = 0;
            for (const Node* k : kids) {
                visit(k);
                h = std::max(h, height[k] + 1);
            }
            height[n] = h;
            pos[n] = (pos[kids.front()] + pos[kids.back()]) / 2;
        };
        visit(root);
        const int H = height[root];
        maxTipChars = std::min(chars, 40);
        QHash<const Node*, C> at;
        if (style == Rectangular) {
            const double step = H ? std::max(CLADO_MIN_STEP, RECT_ASPECT * tips / H) : 1;
            tipX = H * step;
            tipSpacing = 1;
            for (auto it = pos.cbegin(); it != pos.cend(); ++it) at[it.key()] = C((H - height[it.key()]) * step, *it);
        } else {
            tipR = std::max(CLADO_MIN_STEP * H, tips / (2 * PI));
            tipSpacing = 2 * PI * tipR / std::max(tips, 1);
            const double step = H ? tipR / H : 0;
            for (auto it = pos.cbegin(); it != pos.cend(); ++it)
                at[it.key()] = std::polar((H - height[it.key()]) * step, -PI / 2 + *it * 2 * PI / std::max(tips, 1));
        }
        for (auto it = at.cbegin(); it != at.cend(); ++it) {
            const Node* n = it.key();
            if (!n->parent) {
                loc[n] = Local{*it, C(1, 0), 0};
                continue;
            }
            const C q = at.value(n->parent);
            loc[n] = Local{*it - q, C(1, 0), 0};
            reach[n] = style == Rectangular ? it->real() - q.real() : std::abs(*it) - std::abs(q);
        }
    }

    // Standard: a node's frame has its origin at its fork, +x along its growth
    // direction, and unit = its outgoing branch length. All children leave the
    // fork together. Two-child forks split the fan by weight and inscribe each
    // child's bounding circle in its wedge. Forks of 3+ children are packed by
    // the angular range each child covers when grown by half the clearance (see
    // angularSpan): neighbours abut, so sibling subtrees stay a clearance apart;
    // slack becomes even gaps, and if the fan is too tight
    // every child shrinks by a common factor. Returns the bounding circle and pieces.
    Hull standard(const Node* n) {
        const double ownR = own(n);
        if (hidesKids(n)) return {0, ownR, {{C(0, 0), ownR}}};
        const auto kids = ordered(n);
        const size_t m = kids.size();
        // Children's hulls don't depend on where they are placed, so compute them first.
        std::vector<Hull> sub(m);
        for (size_t i = 0; i < m; ++i) sub[i] = standard(kids[i]);
        std::vector<std::pair<C, double>> circles{{C(0, 0), ownR}};
        auto placeAt = [&](size_t i, double mid, double s) {
            const C u = std::polar(1.0, mid);
            loc[kids[i]] = Local{u, u * s, 0};
            circles.push_back({u * (1 + s * sub[i].c), s * sub[i].R});
        };
        auto place = [&](size_t i, double mid, double halfWedge, double want) {
            const double c = sub[i].c, R = sub[i].R;
            const double sb = std::sin(std::min(halfWedge, PI / 2)) * POLY_GAP;
            placeAt(i, mid, R > c * sb ? std::min(want, sb / (R - c * sb)) : want);  // inscribed in the wedge
        };
        // Rigidly rotating the fan keeps the children disjoint and the enclose()
        // circle valid; it only has to stay clear of the incoming stem at angle pi.
        auto shiftFor = [&](double fan, double imbalance) {
            const double room = std::max(0.0, PI - fan / 2 - STD_BACK_GAP);
            return std::clamp(curl, -1.0, 1.0) * imbalance * room;
        };
        if (m == 1) {
            place(0, shiftFor(PI, 1.0), PI / 2, std::sqrt(shrink));
        } else {
            const double fan = std::min(std::max(spread, STD_MAX_FAN), spread + (m - 2) * STD_FAN_STEP);
            const double wmax = weight(kids.back());
            std::vector<double> want(m);
            double rest = 0;
            for (size_t i = 0; i < m; ++i) {
                want[i] = i == m - 1 ? std::sqrt(shrink)  // main stem
                                     : shrink * std::pow(weight(kids[i]) / wmax, STD_WEIGHT_EXP);
                if (i + 1 < m) rest += weight(kids[i]);
            }
            const double imbalance = std::max(0.0, (wmax - rest) / (wmax + rest));  // 0 = balanced fork
            double a = -fan / 2 + shiftFor(fan, imbalance);
            if (m == 2) {  // bifurcation: unchanged
                const std::vector<double> th = wedges(kids, fan);
                for (size_t i = 0; i < m; ++i) {
                    place(i, a + th[i] / 2, th[i] / 2, want[i]);
                    a += th[i];
                }
            } else {
                // Half the clearance around every child; a fork too crowded to give even
                // its leaves that much (each takes 2·asin(pad)) gets proportionally less.
                const double pad = std::min(STD_CLEARANCE / 2, std::sin(0.9 * fan / (2.0 * double(m))));
                std::vector<std::pair<double, double>> sp(m);
                auto total = [&](double k) {  // fan used when every child is scaled by k
                    double t = 0;
                    for (size_t i = 0; i < m; ++i) {
                        sp[i] = angularSpan(sub[i].pieces, k * want[i], pad);
                        t += sp[i].second - sp[i].first;
                    }
                    return t;
                };
                double k = 1;
                if (total(1) > fan) {
                    double lo = 1e-3, hi = 1;
                    for (int it = 0; it < 40; ++it) {
                        const double mk = (lo + hi) / 2;
                        (total(mk) <= fan ? lo : hi) = mk;
                    }
                    k = lo;
                }
                const double used = total(k);  // also leaves sp[] for this k
                const double gap = std::max(0.0, fan - used) / double(m - 1);
                for (size_t i = 0; i < m; ++i) {
                    placeAt(i, a - sp[i].first, k * want[i]);  // this child's range starts at a
                    a += sp[i].second - sp[i].first + gap;
                }
            }
        }
        const auto [x, r] = enclose(circles);
        return {x, r, std::move(circles)};
    }
};

// ---------------------------------------------------- drawing helpers ---
// Liang–Barsky: clip segment a-b to r; false if it lies fully outside.
static bool clipLine(const QRectF& r, QPointF& a, QPointF& b) {
    double t0 = 0, t1 = 1, dx = b.x() - a.x(), dy = b.y() - a.y();
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {a.x() - r.left(), r.right() - a.x(), a.y() - r.top(), r.bottom() - a.y()};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0) {
            if (q[i] < 0) return false;
            continue;
        }
        const double t = q[i] / p[i];
        if (p[i] < 0) { if (t > t1) return false; t0 = std::max(t0, t); }
        else          { if (t < t0) return false; t1 = std::min(t1, t); }
    }
    const QPointF o = a, d(dx, dy);
    a = o + d * t0;
    b = o + d * t1;
    return true;
}

static double segDist(QPointF p, QPointF a, QPointF b) {
    const QPointF d = b - a;
    const double l2 = QPointF::dotProduct(d, d);
    const double t = l2 > 0 ? std::clamp(QPointF::dotProduct(p - a, d) / l2, 0.0, 1.0) : 0.0;
    return QLineF(p, a + d * t).length();
}

// Tapered quadratic branch a -> b (control point c), widths wa -> wb.
// Returns the sampled centre line (for hit tests and label obstacles).
static std::vector<QPointF> drawTaper(QPainter& p, QPointF a, QPointF c, QPointF b, double wa, double wb,
                                      const QColor& col, const QRectF& view) {
    constexpr int N = 12;
    std::vector<QPointF> mid(N + 1);
    QPolygonF left, right;
    for (int i = 0; i <= N; ++i) {
        const double t = double(i) / N, u = 1 - t;
        mid[i] = a * (u * u) + c * (2 * u * t) + b * (t * t);
        QPointF tan = (c - a) * (2 * u) + (b - c) * (2 * t);
        double len = std::hypot(tan.x(), tan.y());
        if (len < 1e-9) { tan = b - a; len = std::max(1e-9, std::hypot(tan.x(), tan.y())); }
        const QPointF nrm = QPointF(-tan.y(), tan.x()) / len * ((wa + (wb - wa) * t) / 2);
        left << mid[i] + nrm;
        right.prepend(mid[i] - nrm);
    }
    QPolygonF poly = left + right;
    const QRectF br = poly.boundingRect();
    if (br.width() > 1e5 || br.height() > 1e5) poly = poly.intersected(QPolygonF(view));  // keep Qt's rasteriser sane
    p.setPen(Qt::NoPen);
    p.setBrush(col);
    p.drawPolygon(poly);
    return mid;
}

// Ways to lay out a label: for each line count k = 1..MAX_WRAP_LINES, the split
// that minimises the widest line (exact linear-partition DP). An option is kept
// only if it is narrower than every option with fewer lines. Never truncates.
static std::vector<QStringList> wrapOptions(const QStringList& words, const QFontMetricsF& fm) {
    const int n = words.size();
    std::vector<double> pre(n + 1, 0);
    for (int i = 0; i < n; ++i) pre[i + 1] = pre[i] + fm.horizontalAdvance(words[i]);
    const double sp = fm.horizontalAdvance(' ');
    auto W = [&](int a, int b) { return pre[b] - pre[a] + (b - a - 1) * sp; };

    const int K = std::min(n, MAX_WRAP_LINES);
    constexpr double INF = 1e300;
    // best[k][j]: smallest possible widest line when words [0, j) fill k lines; cut = start of the last line
    std::vector<std::vector<double>> best(K + 1, std::vector<double>(n + 1, INF));
    std::vector<std::vector<int>> cut(K + 1, std::vector<int>(n + 1, 0));
    best[0][0] = 0;
    for (int k = 1; k <= K; ++k)
        for (int j = k; j <= n; ++j)
            for (int i = k - 1; i < j; ++i)
                if (const double m = std::max(best[k - 1][i], W(i, j)); m < best[k][j]) {
                    best[k][j] = m;
                    cut[k][j] = i;
                }

    std::vector<QStringList> out;
    double prevW = INF;
    for (int k = 1; k <= K; ++k) {
        if (!(best[k][n] < prevW - 0.5)) continue;  // must be visibly narrower
        QStringList lines;
        for (int kk = k, j = n; kk > 0; j = cut[kk][j], --kk)
            lines.prepend(words.mid(cut[kk][j], j - cut[kk][j]).join(' '));
        out.push_back(lines);
        prevW = best[k][n];
    }
    return out;
}

// Points along the arc of radius r round c from angle a0 to a1 (the shorter
// way), limited to the angles at which the view can be seen from c, so a huge
// arc on a zoomed-in tree is still drawn smoothly where it shows.
static QPolygonF arcPoints(C c, double r, double a0, double a1, const QRectF& view) {
    double lo = 0, hi = std::remainder(a1 - a0, 2 * PI);
    if (hi < 0) std::swap(lo, hi);
    if (!view.contains(qpt(c))) {
        if (!view.intersects(QRectF(c.real() - r, c.imag() - r, 2 * r, 2 * r))) return {};
        double rmin = 1e300, rmax = -1e300;
        for (QPointF q : {view.topLeft(), view.topRight(), view.bottomLeft(), view.bottomRight()}) {
            const double rel = std::remainder(std::arg(cpx(q) - c) - a0, 2 * PI);
            rmin = std::min(rmin, rel);
            rmax = std::max(rmax, rel);
        }
        lo = std::max(lo, rmin);
        hi = std::min(hi, rmax);
        if (lo > hi) return {};
    }
    const int n = std::clamp(int(std::ceil(r * (hi - lo) / 3)), 1, 256);
    QPolygonF pts;
    for (int i = 0; i <= n; ++i) pts << qpt(c + std::polar(r, a0 + lo + (hi - lo) * i / n));
    return pts;
}

// ------------------------------------------------------------- canvas ---
class Canvas : public QWidget {
    Q_OBJECT
public:

    Layout lay;  // target layout; what is drawn (shownLoc) animates towards it
    QString selId, cutId;

    explicit Canvas(Model* m) : model(m) {
        setFocusPolicy(Qt::StrongFocus);
        setMinimumSize(300, 200);
        setMouseTracking(true);
        auto setup = [](QVariantAnimation& a, int ms, QEasingCurve::Type curve) {
            a.setDuration(ms);
            a.setStartValue(0.0);
            a.setEndValue(1.0);
            a.setEasingCurve(curve);
        };
        setup(anim, ANIM_MS, QEasingCurve::OutCubic);
        setup(camAnim, 2 * ANIM_MS, QEasingCurve::InOutCubic);
        connect(&anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) { applyFrame(v.toDouble()); });
        connect(&anim, &QVariantAnimation::finished, this, [this] {
            applyFrame(1);
            following = false;
            reanchor();
        });
        connect(&camAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            const double t = v.toDouble();
            cam.f = {camFrom_.o + (camTo_.o - camFrom_.o) * t, lerpZ(camFrom_.z, camTo_.z, t, true)};
            viewUpdated();
        });
        connect(&camAnim, &QVariantAnimation::finished, this, [this] { reanchor(); viewUpdated(); });
        relayout(false);
    }

    // Dropping pictures: the clade under p, highlighted while dragging over it.
    const Node* nodeAt(QPointF p) const { return hitTest(p); }
    void setDragHover(const QString& id) {
        if (id != hoverId) { hoverId = id; update(); }
    }

    bool disks() const { return lay.style == Layout::Disks; }
    bool clado() const { return Layout::isClado(lay.style); }

    // Recompute the layout and animate from what is on screen now. While it
    // animates, the camera keeps the selected node fixed until the user pans or zooms.
    void relayout(bool animate = true) {
        fromLoc_ = animate ? shownLocById_ : QHash<QString, Local>();
        lay.compute(model->root());
        computeTints();
        anim.stop();
        havePrev_ = false;
        shownLoc.clear();  // keys may dangle after a reload
        fixAnchor();
        following = !fromLoc_.isEmpty() && !selId.isEmpty();
        applyFrame(fromLoc_.isEmpty() ? 1 : 0);
        if (!fromLoc_.isEmpty()) anim.start();
    }

    void focusOn(const Node* n) {
        if (!n || !lay.loc.contains(n)) return;
        double mag = std::min(vw(), vh()) * 0.42;
        if (!disks()) {
            const auto f = screenFrame(n);
            const double lo = clado() ? CLADO_FOCUS_MIN / lay.tipSpacing : 120.0;
            mag = std::min(std::max(f ? std::abs(f->z) : lo, lo), mag / lay.extent(n));
        }
        flyTo(n, {centre(), std::polar(mag, absAngle(n))});
    }

    void ensureVisible(const Node* n) {
        if (!n || !lay.loc.contains(n)) return;
        const auto f = screenFrame(n);
        if (!f) return focusOn(n);
        const double s = std::abs(f->z), lo = std::min(vw(), vh());
        const bool inside = vrect().adjusted(60, 60, -60, -60).contains(qpt(f->o));
        if (!inside || (disks() ? s < 30 || s > lo * 0.6 : s < 15)) focusOn(n);
    }

    void fitView() {
        following = false;
        resetCam();
        viewUpdated();
    }

    // Zoom relative to the fitted view, accumulated in log space to survive extreme depths.
    QString zoomText() const {
        const Node* a = anchorNode();
        if (!a) return "-";
        double z = std::log10(std::abs(cam.f.z) / fitScale());
        for (const Node* x = a; x; x = x->parent) z -= std::log10(std::abs(sloc(x).z));
        return z < 4 ? QString::number(std::pow(10.0, z), 'f', 2) + "x" : QString("10^%1x").arg(z, 0, 'f', 1);
    }

    // Exports: the size in logical px of the view or the whole tree (fitted,
    // with the view's long side), and the pixel factor, capped so the image
    // can be allocated.
    struct ExportSize { int w, h; double factor; int pw, ph; };
    ExportSize exportSize(bool whole, double factor) const {
        double w = width(), h = height();
        if (whole) {
            const double bw = std::max(lay.bbox.width(), 1e-9), bh = std::max(lay.bbox.height(), 1e-9), L = std::max(w, h);
            std::tie(w, h) = bw >= bh ? std::pair(L, std::max(200.0, L * bh / bw)) : std::pair(std::max(200.0, L * bw / bh), L);
        }
        const int iw = int(std::lround(w)), ih = int(std::lround(h));
        const double f = std::min({factor, MAX_EXPORT_SIDE / double(std::max(iw, ih)), std::sqrt(MAX_EXPORT_PIXELS / (double(iw) * ih))});
        return {iw, ih, f, int(std::lround(iw * f)), int(std::lround(ih * f))};
    }
    // Clades an export would draw: every laid-out one for the whole tree, else those on screen.
    int exportCount(bool whole) const { return whole ? lay.count() : int(items_.size()); }

    // Paint at logical size w x h into p (which the caller scales), then
    // restore the on-screen view.
    void renderTo(QPainter& p, int w, int h, bool whole, bool transparent) {
        const Cam savedCam = cam;
        const QString savedHover = std::exchange(hoverId, QString());
        vp_ = QSize(w, h);
        exporting_ = true;
        transparent_ = transparent;
        if (whole) resetCam();
        paint(p);
        vp_ = QSize();
        exporting_ = transparent_ = false;
        cam = savedCam;
        hoverId = savedHover;
        update();  // items_ and hit areas are rebuilt by the next paint
    }

signals:
    void clicked(const QString& id);
    void doubleClicked(const QString& id);
    void contextMenu(const QString& id, const QPoint& global);
    void viewChanged();

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        paint(p);
    }

    // A clade's info appears as a tooltip while the pointer rests on it.
    bool event(QEvent* e) override {
        if (e->type() != QEvent::ToolTip) return QWidget::event(e);
        const auto he = static_cast<QHelpEvent*>(e);
        const Node* n = hitTest(he->pos());
        if (!n || n->info.trimmed().isEmpty()) {
            QToolTip::hideText();
            e->ignore();
            return true;
        }
        QString info = n->info.trimmed();
        if (info.size() > 600) info = info.left(600).trimmed() + "…";
        QToolTip::showText(he->globalPos(), QString("<b>%1</b><br>%2").arg(n->name.toHtmlEscaped(),
                           info.toHtmlEscaped().replace('\n', "<br>")), this);
        return true;
    }

    void mousePressEvent(QMouseEvent* e) override {
        QToolTip::hideText();
        pressPos = lastPos = e->position();
        dragBtn = e->button();
        moved = false;
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (dragBtn == Qt::NoButton) return updateHover(e->position());
        moved = moved || QLineF(e->position(), pressPos).length() > 4;
        if (moved) {
            following = false;
            panBy(e->position() - lastPos);
            viewUpdated();
        }
        lastPos = e->position();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        const auto btn = std::exchange(dragBtn, Qt::NoButton);
        if (moved || btn != e->button()) return updateHover(e->position());
        const Node* hit = hitTest(e->position());
        const QString id = hit ? hit->id : QString();
        if (btn == Qt::LeftButton) emit clicked(id);
        else if (btn == Qt::RightButton) emit contextMenu(id, e->globalPosition().toPoint());
    }
    void mouseDoubleClickEvent(QMouseEvent* e) override {
        dragBtn = Qt::NoButton;
        if (e->button() != Qt::LeftButton) return;
        if (const Node* hit = hitTest(e->position())) emit doubleClicked(hit->id);
    }
    void wheelEvent(QWheelEvent* e) override {
        const bool fast = e->modifiers() & Qt::ShiftModifier;
        double notches = e->angleDelta().y() / 120.0;
        if (notches == 0 && fast) notches = e->angleDelta().x() / 120.0;  // some platforms turn Shift+wheel horizontal
        if (notches == 0) return;
        QToolTip::hideText();
        following = false;
        zoomBy(std::pow(fast ? FAST_ZOOM_STEP : ZOOM_STEP, notches), e->position());
        update();
        updateHover(e->position());
        emit viewChanged();
    }
    void leaveEvent(QEvent*) override {
        if (!hoverId.isEmpty()) { hoverId.clear(); update(); }
        unsetCursor();
    }

private:
    // A node as drawn this frame: screen centre, drawn radius, frame scale (px),
    // growth direction on screen, tree depth.
    struct Item { const Node* n; QPointF s; double r, lenPx, angle; int depth; double branchPx; };
    // The branch into `child`, from its parent's frame pf to its own frame cf (depth = parent's).
    struct Branch { const Node* child; Frame pf, cf; int depth; };
    struct HitSeg { QPointF a, b; double hw; const Node* n; };
    struct Seg { QPointF a, b; double pad; QRectF box; const Node *p, *c; };  // branch piece as a label obstacle

    // Does a rect touch any (padded) branch piece accepted by `want`? A uniform
    // grid over the pieces; every rect a caller tests lies in nearView, so
    // clamping to it loses nothing. Exact clip test.
    using SegTest = std::function<bool(const QRectF&, const std::function<bool(const Seg&)>&)>;
    static SegTest segFinder(const std::vector<Seg>& segs, const QRectF& nearView) {
        constexpr double CELL = 64;
        struct State { QHash<QPair<int, int>, std::vector<int>> grid; std::vector<int> stamp; int query = 0; };
        auto st = std::make_shared<State>();
        auto forCells = [nearView](const QRectF& r, auto&& f) {
            if (!r.intersects(nearView)) return;
            const QRectF c = r.intersected(nearView);
            for (int x = int(std::floor(c.left() / CELL)); x <= int(std::floor(c.right() / CELL)); ++x)
                for (int y = int(std::floor(c.top() / CELL)); y <= int(std::floor(c.bottom() / CELL)); ++y)
                    f(qMakePair(x, y));
        };
        for (int i = 0; i < int(segs.size()); ++i) forCells(segs[i].box, [&](QPair<int, int> k) { st->grid[k].push_back(i); });
        st->stamp.assign(segs.size(), -1);
        return [st, forCells, &segs](const QRectF& r, const std::function<bool(const Seg&)>& want) {
            ++st->query;
            bool hit = false;
            forCells(r, [&](QPair<int, int> k) {
                if (hit) return;
                const auto it = st->grid.constFind(k);
                if (it == st->grid.cend()) return;
                for (int i : *it) {
                    if (st->stamp[i] == st->query) continue;
                    st->stamp[i] = st->query;
                    const Seg& s = segs[i];
                    if (!s.box.intersects(r) || !want(s)) continue;
                    QPointF a = s.a, b = s.b;
                    if (clipLine(r.adjusted(-s.pad, -s.pad, s.pad, s.pad), a, b)) { hit = true; return; }
                }
            });
            return hit;
        };
    }
    struct Cam { QString anchor; Frame f{C(0, 0), C(300, 0)}; };  // the anchor node's frame on screen

    Model* model;
    Cam cam;
    QSize vp_;  // set while rendering an export: the viewport size used instead of the widget's
    bool exporting_ = false, transparent_ = false;
    QHash<const Node*, std::pair<QColor, int>> tint_;  // chosen colour and the depth of the clade that set it
    QHash<const Node*, Local> shownLoc;  // frames as drawn now
    // animation state is keyed by id: node pointers may have been freed by a reload
    QVariantAnimation anim, camAnim;
    QHash<QString, Local> fromLoc_, shownLocById_;
    Frame camFrom_{}, camTo_{};
    bool following = false, havePrev_ = false;  // pin the selected node at followPrev_ during relayout
    C followPrev_;
    // input and last-paint state
    QPointF pressPos, lastPos;
    Qt::MouseButton dragBtn = Qt::NoButton;
    bool moved = false;
    QString hoverId;
    std::vector<Item> items_;
    std::vector<Branch> branches_;
    std::vector<HitSeg> hitSegs_;
    // a label's box and clade; rotated tip labels also keep their own frame:
    // origin o, angle a, and the extent x0..x1, -hh..hh along it
    struct LabelHit { QRectF box; QString id; bool rot = false; QPointF o; double a = 0, x0 = 0, x1 = 0, hh = 0; };
    std::vector<LabelHit> labelHits;

    void viewUpdated() { update(); emit viewChanged(); }
    int vw() const { return vp_.isValid() ? vp_.width() : width(); }
    int vh() const { return vp_.isValid() ? vp_.height() : height(); }
    QRectF vrect() const { return QRectF(0, 0, vw(), vh()); }

    void computeTints() {
        tint_.clear();
        if (!model->root()) return;
        struct Step { const Node* n; std::optional<std::pair<QColor, int>> t; int depth; };
        std::vector<Step> stack{{model->root(), std::nullopt, 0}};
        while (!stack.empty()) {
            auto [n, t, d] = stack.back();
            stack.pop_back();
            if (!n->color.isEmpty()) t = std::pair(QColor(n->color), d);
            if (t) tint_.insert(n, *t);
            for (auto& k : n->kids) stack.push_back({k.get(), t, d + 1});
        }
    }

    // A clade's colour: its own or an ancestor's chosen hue at the theme's
    // brightness, every other level a little darker so nesting stays visible.
    // Uncoloured clades keep the depth colours.
    QColor nodeColor(const Node* n, int d, double bright) const {
        const auto it = tint_.constFind(n);
        if (it == tint_.cend()) return depthColor(d, bright);
        const QColor& c = it->first;
        return QColor::fromHsvF(std::max(0.0f, c.hsvHueF()), c.hsvSaturationF(),
                                std::min(1.0, T.val * bright) * ((d - it->second) % 2 ? 0.84 : 1.0));
    }
    C centre() const { return C(vw() / 2.0, vh() / 2.0); }
    const Node* anchorNode() const { return model->find(cam.anchor); }
    bool inCut(const Node* n) const { const Node* c = model->find(cutId); return c && c->contains(n); }

    Local sloc(const Node* n) const {
        if (auto it = shownLoc.constFind(n); it != shownLoc.cend()) return *it;
        return lay.loc.value(n, Local{});
    }

    // rotation of n's frame on screen (fixed by the layout; the view itself never rotates)
    double absAngle(const Node* n) const {
        double a = 0;
        for (const Node* x = n; x; x = x->parent) a += std::arg(lay.loc.value(x, Local{}).z);
        return a;
    }

    bool covers(C c, double r) const {  // the circle contains the whole widget
        for (QPointF q : {QPointF(0, 0), QPointF(vw(), 0), QPointF(0, vh()), QPointF(vw(), vh())})
            if (std::norm(cpx(q) - c) > r * r) return false;
        return true;
    }

    double fitScale() const {
        const double bw = std::max(lay.bbox.width(), 2.0), bh = std::max(lay.bbox.height(), 2.0);
        auto fit = [&](double lw, double lh) {
            return std::min(std::max(100.0, vw() - FIT_MARGIN - lw) / bw, std::max(100.0, vh() - FIT_MARGIN - lh) / bh);
        };
        if (!clado()) return fit(0, 0);
        // Leave room for the tip labels: right of a rectangular tree, all round a
        // circular one. Their size depends on the scale, so settle it in two passes.
        double s = fit(0, 0);
        for (int i = 0; i < 2; ++i) {
            const int px = tipFont(s);
            const double room = px >= CLADO_MIN_FONT ? px * CHAR_EM * lay.maxTipChars + 10 : 0;
            s = lay.style == Layout::Circular ? fit(2 * room, 2 * room) : fit(room, 0);
        }
        return s;
    }

    // Tip label size at scale s (px per unit); below CLADO_MIN_FONT tips go unlabelled.
    int tipFont(double s) const { return std::min(CLADO_MAX_FONT, int(std::floor(s * lay.tipSpacing * CLADO_TIP_FONT))); }

    void resetCam() {
        camAnim.stop();
        const Node* r = model->root();
        if (!r || !lay.loc.contains(r)) return;
        const double s = fitScale();
        cam.anchor = r->id;
        cam.f = compose(Frame{centre() - s * cpx(lay.bbox.center()), C(s, 0)}, lay.loc.value(r));
        reanchor();
    }

    // Keep the anchor valid after the tree changed (climb out of collapsed subtrees).
    void fixAnchor() {
        if (!model->root()) return;
        const Node* a = anchorNode();
        if (!a) return resetCam();
        while (!lay.loc.contains(a) && a->parent) {
            cam.f = uncompose(cam.f, fromLoc_.value(a->id, Local{}));
            a = a->parent;
        }
        cam.anchor = a->id;
    }

    // n's frame on screen, reached from the anchor via their common ancestor.
    std::optional<Frame> screenFrame(const Node* n) const {
        const Node* a = anchorNode();
        if (!a || !n || !lay.loc.contains(n)) return std::nullopt;
        const Node* l = a;
        while (!l->contains(n)) l = l->parent;
        Frame d = cam.f;
        for (const Node* x = a; x != l; x = x->parent) d = uncompose(d, sloc(x));
        std::vector<const Node*> path;
        for (const Node* x = n; x != l; x = x->parent) path.push_back(x);
        for (auto it = path.rbegin(); it != path.rend(); ++it) d = compose(d, sloc(*it));
        return finiteFrame(d) ? std::optional(d) : std::nullopt;
    }

    // Where the branch into n starts: its parent's frame (standard: a unit trunk below the root).
    std::optional<Frame> stemFrom(const Node* n, const Frame& f) const {
        if (n->parent) return uncompose(f, sloc(n));
        if (lay.style == Layout::Standard) return Frame{f.o - f.z, f.z};
        return std::nullopt;
    }

    // Move the anchor up while its subtree is small on screen, and down into
    // the child under the view centre while that child is big. The gap between
    // the thresholds prevents ping-pong.
    void reanchor() {
        if (camAnim.state() == QAbstractAnimation::Running) return;
        const Node* a = anchorNode();
        if (!a) return;
        const double lo = std::max(1, std::min(vw(), vh())), hi = std::max(vw(), vh());
        for (int guard = 0; guard < 100000; ++guard) {
            const double R = std::abs(cam.f.z) * lay.extent(a);
            if (a->parent && R < lo * 0.25) {
                cam.f = uncompose(cam.f, sloc(a));
                a = a->parent;
                continue;
            }
            const Node* next = nullptr;
            if (R > hi * 2 && !Layout::hidesKids(a))
                for (auto& k : a->kids) {
                    const Frame cf = compose(cam.f, sloc(k.get()));
                    const double kr = std::abs(cf.z) * lay.extent(k.get());
                    if (kr > lo * 0.5 && std::abs(cf.o - centre()) < kr) {
                        next = k.get();
                        cam.f = cf;
                        break;
                    }
                }
            if (!next) break;
            a = next;
        }
        cam.anchor = a->id;
    }

    void flyTo(const Node* n, Frame target) {
        camAnim.stop();
        following = false;
        const auto d = screenFrame(n);
        cam.anchor = n->id;
        if (d && std::abs(d->z) >= 1e-6 && std::abs(d->z) <= 1e12) {
            cam.f = camFrom_ = *d;
            camTo_ = target;
            camAnim.start();
            return;
        }
        cam.f = target;  // too far off to animate sensibly: jump
        reanchor();
        viewUpdated();
    }

    void panBy(QPointF d) {
        camAnim.stop();
        cam.f.o += cpx(d);
        reanchor();
    }

    void zoomBy(double f, QPointF p) {
        camAnim.stop();
        const double s = std::abs(cam.f.z);
        if (s * f > CAM_MAX_SCALE) f = CAM_MAX_SCALE / s;
        if (const Node* r = model->root())
            if (const auto rf = screenFrame(r)) {
                const double rr = std::abs(rf->z) * lay.extent(r);
                if (rr * f < CAM_MIN_ROOT_PX) f = CAM_MIN_ROOT_PX / rr;
            }
        cam.f.o = cpx(p) + (cam.f.o - cpx(p)) * f;
        cam.f.z *= f;
        reanchor();
    }

    // Interpolate parent-relative frames; new nodes grow out of their parent's origin.
    void applyFrame(double t) {
        shownLoc.clear();
        shownLocById_.clear();
        for (auto it = lay.loc.cbegin(); it != lay.loc.cend(); ++it) {
            Local L = *it;
            if (t < 1 && it.key()->parent)
                L = lerp(fromLoc_.value(it.key()->id, Local{C(0, 0), L.z * 0.02, L.dir}), L, t);
            shownLoc[it.key()] = L;
            shownLocById_[it.key()->id] = L;
        }
        levelCamera();
        if (following && camAnim.state() != QAbstractAnimation::Running)
            if (const auto d = screenFrame(model->find(selId))) {
                if (havePrev_) {
                    cam.f.o += followPrev_ - d->o;
                    emit viewChanged();
                } else {
                    followPrev_ = d->o;
                    havePrev_ = true;
                }
            }
        update();
    }
    // The view never rotates: the anchor's on-screen angle must equal the sum
    // of the shown frame rotations from the anchor up to the root. A relayout
    // changes those rotations, so counter-rotate the camera about a pivot
    // (the selection if visible, else the view centre). Summing angles instead
    // of composing frames stays exact at any zoom depth.
    void levelCamera() {
        if (camAnim.state() == QAbstractAnimation::Running) return;  // flight targets are already level
        const Node* a = anchorNode();
        if (!a) return;
        double want = 0;
        for (const Node* x = a; x; x = x->parent) want += std::arg(sloc(x).z);
        const double err = std::remainder(want - std::arg(cam.f.z), 2 * PI);
        if (std::abs(err) < 1e-12) return;
        C pivot = centre();
        if (const auto s = screenFrame(model->find(selId)); s && vrect().contains(qpt(s->o))) pivot = s->o;
        const C rot = std::polar(1.0, err);
        cam.f = {pivot + rot * (cam.f.o - pivot), rot * cam.f.z};
    }
    Item makeItem(const Node* n, const Frame& f, int depth) const {
        const double s = std::abs(f.z);
        const bool leaf = Layout::hidesKids(n);
        if (clado())  // branchPx: the length of the branch into it
            return {n, qpt(f.o), leaf ? CLADO_TIP_R : CLADO_NODE_R, s, 0, depth,
                    n->parent ? s * lay.reach.value(n) : 1e300};
        const double r = disks() ? s : std::max(3.0, s * INSIDE_NODE);
        // Standard: a leaf has no outgoing branch, so its size on screen is the branch drawn to it.
        double len = s;
        if (!disks() && leaf && n->parent)
            if (const Local L = sloc(n); std::abs(L.z) > 0) len = s / std::abs(L.z) * std::abs(L.o);
        return {n, qpt(f.o), r, s, std::arg(f.z) + sloc(n).dir, depth, len};
    }

    // Collect visible nodes and branches: the anchor's subtree, then each
    // ancestor with its other subtrees. Disks stop once a disc covers the whole
    // view (nothing outside it can be visible); standard climbs to the root.
    void computeItems() {
        items_.clear();
        branches_.clear();
        const Node* A = anchorNode();
        if (!A || !lay.loc.contains(A)) return;
        const double margin = disks() ? 0 : clado() ? CLADO_MARGIN : 100, minPx = disks() ? MIN_PX : 0.0;
        auto visible = [&](const Node* n, const Frame& f) {
            const double R = std::abs(f.z) * lay.extent(n);
            return R >= minPx && f.o.real() + R > -margin && f.o.real() - R < vw() + margin &&
                   f.o.imag() + R > -margin && f.o.imag() - R < vh() + margin;
        };
        // n plus all visible subtrees below it, except the one rooted at `skip`
        std::function<void(const Node*, const Frame&, int, const Node*)> down =
            [&](const Node* n, const Frame& f, int depth, const Node* skip) {
                if (!visible(n, f)) return;
                items_.push_back(makeItem(n, f, depth));
                if (Layout::hidesKids(n)) return;
                for (auto& k : n->kids)
                    if (k.get() != skip) {
                        const Frame cf = compose(f, sloc(k.get()));
                        branches_.push_back({k.get(), f, cf, depth});
                        down(k.get(), cf, depth + 1, nullptr);
                    }
            };
        int depth = A->depth();
        if (const auto pf = stemFrom(A, cam.f)) branches_.push_back({A, *pf, cam.f, depth - 1});
        down(A, cam.f, depth, nullptr);
        Frame d = cam.f;
        for (const Node* c = A; c->parent; c = c->parent, --depth) {
            if (disks() && covers(d.o, std::abs(d.z))) break;
            const Frame pd = uncompose(d, sloc(c));
            if (!finiteFrame(pd) || std::abs(pd.z) > CAM_MAX_UP) break;
            if (const auto ppf = stemFrom(c->parent, pd)) branches_.push_back({c->parent, *ppf, pd, depth - 2});
            down(c->parent, pd, depth - 1, c);
            d = pd;
        }
        std::stable_sort(items_.begin(), items_.end(), [](const Item& a, const Item& b) { return a.depth < b.depth; });
    }

    void updateHover(QPointF pos) {
        const Node* h = hitTest(pos);
        h ? setCursor(Qt::PointingHandCursor) : unsetCursor();
        if (const QString id = h ? h->id : QString(); id != hoverId) {
            hoverId = id;
            QToolTip::hideText();
            update();
        }
    }

    // Disks: labels, then the smallest disc under the cursor. Standard: a node
    // hit exactly, then labels, then a node within 5 px, then a branch (which
    // selects the clade it leads to).
    const Node* hitTest(QPointF p) const {
        auto label = [&]() -> const Node* {
            for (auto it = labelHits.rbegin(); it != labelHits.rend(); ++it) {  // topmost first
                if (!it->box.contains(p)) continue;
                if (it->rot) {  // a rotated tip label: test in its own frame
                    const C q = (cpx(p) - cpx(it->o)) * std::polar(1.0, -it->a);
                    if (q.real() < it->x0 || q.real() > it->x1 || std::abs(q.imag()) > it->hh) continue;
                }
                if (const Node* n = model->find(it->id)) return n;
            }
            return nullptr;
        };
        const Node* best = nullptr;
        if (disks()) {
            if (const Node* n = label()) return n;
            double br = 1e300;
            for (const Item& it : items_)
                if (it.r < br && QLineF(it.s, p).length() <= it.r) { best = it.n; br = it.r; }
            return best;
        }
        double bd = 1e18;
        bool exact = false;
        for (const Item& it : items_)
            if (const double d = QLineF(it.s, p).length(); d <= it.r + 5 && d < bd) {
                best = it.n;
                bd = d;
                exact = d <= it.r;
            }
        if (exact) return best;
        if (const Node* n = label()) return n;
        if (best) return best;
        double bsd = 3;
        for (const HitSeg& s : hitSegs_)
            if (const double d = segDist(p, s.a, s.b) - s.hw; d < bsd) { bsd = d; best = s.n; }
        return best;
    }

    void paint(QPainter& p);
    std::vector<Seg> drawBranches(QPainter& p);
    std::vector<Seg> drawCladoBranches(QPainter& p);
    void drawCladoLabels(QPainter& p, const std::vector<Seg>& segs);

    // Uncoloured branches in the text colour, as in print; coloured clades in their colour.
    QColor lineColor(const Node* n, int d) const {
        if (inCut(n)) return T.cut;
        return tint_.contains(n) ? nodeColor(n, d, 0.9) : T.fg;
    }
    // The root's position on screen: a circular tree's centre.
    std::optional<C> cladoCentre() const {
        const auto f = screenFrame(model->root());
        return f ? std::optional(f->o) : std::nullopt;
    }
    void drawNodes(QPainter& p);
    void drawInsideLabels(QPainter& p);
    void drawLabels(QPainter& p, const std::vector<Seg>& segs);
};

void Canvas::paint(QPainter& p) {
    p.setRenderHint(QPainter::Antialiasing);
    if (!transparent_) p.fillRect(vrect(), T.bg);
    labelHits.clear();
    hitSegs_.clear();
    if (!model->isOpen()) {
        items_.clear();
        branches_.clear();
        p.setPen(T.dim);
        p.drawText(vrect(), Qt::AlignCenter, "No file open — use File ▸ Open or File ▸ New");
        return;
    }
    computeItems();
    const auto segs = drawBranches(p); drawNodes(p); drawLabels(p, segs);
    if (selId.isEmpty() && !exporting_) {
        p.setFont(font());
        p.setPen(T.dim);
        p.drawText(10, 20, "Click a node to select · wheel zoom (Shift = fast) · drag pan · "
                           "double-click to edit · right-click for menu · arrows navigate · Ctrl+F search");
    }
}

// Standard only: tapered branches, culled to the view. Returns them as
// label obstacles.
std::vector<Canvas::Seg> Canvas::drawBranches(QPainter& p) {
    std::vector<Seg> segs;
    if (disks()) return segs;
    if (clado()) return drawCladoBranches(p);
    const QRectF view = vrect().adjusted(-60, -60, 60, 60);
    for (const Branch& br : branches_) {
        const QPointF a = qpt(br.pf.o), b = qpt(br.cf.o);
        const double ps = std::abs(br.pf.z);
        const double wa = std::max(1.0, ps * STD_WIDTH), wb = std::max(1.0, std::abs(br.cf.z) * STD_WIDTH);
        const double m = std::max(wa, wb);
        const QPointF ctrl = a + qpt(br.pf.z / ps) * (QLineF(a, b).length() * STD_CURVE);
        if (!view.intersects(QPolygonF({a, b, ctrl}).boundingRect().adjusted(-m, -m, m, m))) continue;
        const QColor col = inCut(br.child) ? T.cut.darker(140) : nodeColor(br.child, br.depth, 0.7);
        const auto mid = drawTaper(p, a, ctrl, b, wa, wb, col, view);
        const double n = double(mid.size() - 1);
        for (size_t i = 0; i + 1 < mid.size(); ++i) {
            // the taper is linear in t, so a piece is widest at one of its ends
            const double w = std::max(wa + (wb - wa) * (i / n), wa + (wb - wa) * ((i + 1) / n));
            hitSegs_.push_back({mid[i], mid[i + 1], w / 2, br.child});
            const double pad = w / 2 + 1;
            segs.push_back({mid[i], mid[i + 1], pad,
                            QRectF(mid[i], mid[i + 1]).normalized().adjusted(-pad, -pad, pad, pad),
                            br.child->parent, br.child});
        }
    }
    return segs;
}

// Nodes, parents first (items_ is sorted by depth), then selection / cut rings.
void Canvas::drawNodes(QPainter& p) {
    const bool dk = disks();
    for (const Item& v : items_) {
        if (clado()) {
            p.setPen(Qt::NoPen);
            p.setBrush(lineColor(v.n, v.depth));
            p.drawEllipse(v.s, v.r, v.r);
            continue;
        }
        const bool cut = inCut(v.n);
        const QColor fill = cut ? T.cut.darker(160) : nodeColor(v.n, v.depth, dk ? 0.55 : 1.0);
        if (covers(cpx(v.s), v.r)) { p.fillRect(vrect(), fill); continue; }  // fills the view: skip the huge ellipse
        p.setPen(QPen(cut ? T.cut : nodeColor(v.n, v.depth, dk ? 1.0 : 0.65), std::clamp(v.r * (dk ? 0.02 : 0.12), 1.0, 3.0)));
        p.setBrush(fill);
        p.drawEllipse(v.s, v.r, v.r);
    }
    p.setBrush(Qt::NoBrush);
    const Node *sel = model->find(selId), *cut = model->find(cutId);
    for (const Item& v : items_) {
        if (v.r > 1e5) continue;
        if (v.n == sel) { p.setPen(QPen(T.accent, 2)); p.drawEllipse(v.s, v.r + 4, v.r + 4); }
        if (v.n == cut) { p.setPen(QPen(T.cut, 2, Qt::DashLine)); p.drawEllipse(v.s, v.r + 8, v.r + 8); }
    }
}

// Cladograms label their tips and branches; the other layouts put each name inside its node.
void Canvas::drawLabels(QPainter& p, const std::vector<Seg>& segs) {
    if (clado()) return drawCladoLabels(p, segs);
    drawInsideLabels(p);
}

// Labels inside nodes: each name at the largest size that fits its disc (on
// Disks, a clade with daughters uses the band at the top of its disc), wrapped
// onto the lines that allow the largest; too small to read, it is left out, except for the selected or hovered clade, which gets a
// label over its node instead.
void Canvas::drawInsideLabels(QPainter& p) {
    const Node *sel = model->find(selId), *cut = model->find(cutId), *hov = model->find(hoverId);
    constexpr double REF = 100, LINE = 1.2;
    QFont ref = font();
    ref.setPixelSize(int(REF));
    const QFontMetricsF rfm(ref);
    const QRectF view = vrect();
    std::vector<const Item*> small;
    int drawn = 0;
    for (const Item& v : items_) {
        const bool named = v.n == sel || v.n == hov;
        const bool band = disks() && !Layout::hidesKids(v.n);
        const QPointF c = band ? QPointF(v.s.x(), v.s.y() - v.r * 0.8) : v.s;
        const double rr = band ? v.r * 0.15 : v.r;
        if (rr < INSIDE_MIN_FONT || !view.intersects(QRectF(c.x() - rr, c.y() - rr, 2 * rr, 2 * rr))) {
            if (named) small.push_back(&v);
            continue;
        }
        QStringList words = v.n->name.split(' ', Qt::SkipEmptyParts);
        if (words.isEmpty()) words << "?";
        if (v.n == cut) words[0] = "✂ " + words[0];
        if (v.n->collapsed && !v.n->kids.empty()) words << QString("[+%1]").arg(v.n->countDesc());
        QStringList lines;
        double px = 0;
        for (const QStringList& o : wrapOptions(words, rfm)) {  // the text's half-diagonal within the disc
            double w = 0;
            for (const QString& s : o) w = std::max(w, rfm.horizontalAdvance(s));
            const double k = std::min(INSIDE_MAX_FONT, INSIDE_FILL * rr * REF / std::hypot(w / 2, o.size() * LINE * REF / 2));
            if (k > px) { px = k; lines = o; }
        }
        if (px < INSIDE_MIN_FONT) {
            if (named) small.push_back(&v);
            continue;
        }
        if (drawn++ >= MAX_LABELS * 4) break;
        QFont f = font();
        f.setPixelSize(int(px));
        p.setFont(f);
        const QColor fill = inCut(v.n) ? T.cut.darker(160) : nodeColor(v.n, v.depth, disks() ? 0.55 : 1.0);
        p.setPen(qGray(fill.rgb()) > 140 ? QColor("#10131e") : QColor("#f4f6fb"));
        const double lineH = int(px) * LINE, top = c.y() - (lines.size() - 1) * lineH / 2;
        for (int i = 0; i < lines.size(); ++i)
            p.drawText(QRectF(c.x() - rr, top + i * lineH - lineH / 2, 2 * rr, lineH), Qt::AlignCenter, lines[i]);
    }
    for (const Item* v : small) {  // the selection and the hovered clade are always named
        QFont f = font();
        f.setPixelSize(13);
        const QFontMetricsF fm(f);
        const QString name = v->n->name.isEmpty() ? "?" : v->n->name;
        const double w = fm.horizontalAdvance(name) + 10, h = 19;
        const QRectF b(std::round(v->s.x() - w / 2), std::round(v->s.y() - v->r - 6 - h), w, h);
        p.setPen(QPen(v->n == sel ? T.accent : T.dim, 1));
        p.setBrush(T.labelBgHover);
        p.drawRoundedRect(b, 5, 5);
        p.setFont(f);
        p.setPen(v->n == sel ? T.accent : T.fg);
        p.drawText(b, Qt::AlignCenter, name);
        labelHits.push_back({b, v->n->id});
    }
}

// Right-angled branches: along the parent's line to the daughter's level,
// then across to it. Rectangular: a vertical then a horizontal segment.
// Circular: an arc round the root at the parent's radius, then a radial line.
std::vector<Canvas::Seg> Canvas::drawCladoBranches(QPainter& p) {
    std::vector<Seg> segs;
    const bool circ = lay.style == Layout::Circular;
    const QRectF view = vrect().adjusted(-60, -60, 60, 60);
    const auto c = cladoCentre();
    if (!c) return segs;
    p.setBrush(Qt::NoBrush);
    auto piece = [&](const QPolygonF& pts, const Branch& br) {
        if (pts.size() < 2 || !view.intersects(pts.boundingRect())) return;
        p.setPen(QPen(lineColor(br.child, br.depth), CLADO_LINE, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(pts);
        const double pad = CLADO_LINE / 2 + 1;
        for (int i = 0; i + 1 < pts.size(); ++i) {
            hitSegs_.push_back({pts[i], pts[i + 1], CLADO_LINE / 2 + 1, br.child});
            segs.push_back({pts[i], pts[i + 1], pad, QRectF(pts[i], pts[i + 1]).normalized().adjusted(-pad, -pad, pad, pad),
                            br.child->parent, br.child});
        }
    };
    for (const Branch& br : branches_) {
        const C P = br.pf.o, Q = br.cf.o;
        if (circ) {
            const double rp = std::abs(P - *c), aq = std::arg(Q - *c);
            const C corner = *c + std::polar(rp, aq);
            if (rp > 0.5) piece(arcPoints(*c, rp, std::arg(P - *c), aq, view), br);
            piece(QPolygonF({qpt(corner), qpt(Q)}), br);
        } else {
            const C corner = P + br.pf.z * C(0, sloc(br.child).o.imag());
            piece(QPolygonF({qpt(P), qpt(corner), qpt(Q)}), br);
        }
    }
    return segs;
}

// Tip labels run outward from the tips: horizontal beside a rectangular
// tree, radial round a circular one (turned over on the left half so they
// read left to right). They are sized to the tip spacing, so they cannot
// overlap each other, and left out when too small to read. Clade labels are
// placed greedily, biggest clades first, along the branch into the clade and
// clear of every line, dot and label already placed; a circular tree keeps
// them inside the circle of tips.
void Canvas::drawCladoLabels(QPainter& p, const std::vector<Seg>& segs) {
    const bool circ = lay.style == Layout::Circular;
    const Node *sel = model->find(selId), *cut = model->find(cutId), *hov = model->find(hoverId);
    const auto centre = cladoCentre();
    if (!centre) return;
    const C c = *centre;
    const double s = std::abs(cam.f.z);
    const int tipPx = tipFont(s);
    const QRectF view = vrect(), inner = view.adjusted(4, 4, -4, -4), nearView = view.adjusted(-120, -120, 120, 120);
    auto text = [&](const Node* n) {
        return (n == cut ? "✂ " : "") + (n->name.isEmpty() ? QString("?") : n->name) +
               (n->collapsed && !n->kids.empty() ? QString(" [+%1]").arg(n->countDesc()) : QString());
    };
    struct Tip { const Node* n; QPointF o; double a; bool flip; double w, h; QString str; QFont font; QRectF box; };
    std::vector<Tip> tips;
    std::vector<QRectF> placed;
    for (const Item& v : items_) {
        if (!Layout::hidesKids(v.n)) continue;
        const bool force = v.n == sel || v.n == hov;
        int px = tipPx;
        if (px < CLADO_MIN_FONT) {
            if (!force) continue;
            px = 11;
        }
        QFont f = font();
        f.setPixelSize(px);
        const QString str = text(v.n);
        const double w = QFontMetricsF(f).horizontalAdvance(str) + 4, h = std::round(px * 1.25);
        const double a = circ ? std::arg(cpx(v.s) - c) : 0;
        const C o = cpx(v.s) + std::polar(v.r + 4, a), far = o + std::polar(w, a);
        const QRectF box = QRectF(qpt(o), qpt(far)).normalized().adjusted(-h / 2, -h / 2, h / 2, h / 2);
        if (!box.intersects(view)) continue;
        if (!circ) placed.push_back(box);
        tips.push_back({v.n, qpt(o), a, circ && std::cos(a) < 0, w, h, str, f, box});
    }

    // clade labels; node dots join the grid of obstacles as zero-length pieces
    std::vector<Seg> obstacles = segs;
    for (const Item& v : items_)
        if (nearView.contains(v.s)) {
            const double pad = v.r + 2;
            obstacles.push_back({v.s, v.s, pad, QRectF(v.s, v.s).adjusted(-pad, -pad, pad, pad), nullptr, v.n});
        }
    const auto anySeg = segFinder(obstacles, nearView);
    const double tipLimit = lay.tipR * s - 2;  // circular: clade labels stay inside the tips
    auto blocked = [&](const QRectF& r) {
        if (!inner.contains(r)) return true;
        if (circ)
            for (QPointF q : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight()})
                if (std::abs(cpx(q) - c) > tipLimit) return true;
        const QRectF g = r.adjusted(-LABEL_GAP, -LABEL_GAP, LABEL_GAP, LABEL_GAP);
        if (std::any_of(placed.begin(), placed.end(), [&](const QRectF& q) { return q.intersects(g); })) return true;
        return anySeg(r, [](const Seg&) { return true; });
    };
    QFont cladeFont = font();
    cladeFont.setPixelSize(std::clamp(int(std::floor(s * lay.tipSpacing * 0.8)), 10, 13));
    const QFontMetricsF fm(cladeFont);
    struct Lbl { QRectF box; QString text; const Node* n; bool forced; };
    auto makeLabel = [&](const Item& v, bool force) -> std::optional<Lbl> {
        const QStringList words = text(v.n).split(' ', Qt::SkipEmptyParts);
        auto opts = wrapOptions(words.isEmpty() ? QStringList{"?"} : words, fm);
        if (opts.size() > 3) opts.resize(3);
        // the branch into the clade: from the corner on the parent's line to the node
        const C N = cpx(v.s);
        C K = N;
        if (v.n->parent) {
            const C P = uncompose(Frame{N, cam.f.z}, sloc(v.n)).o;
            K = circ ? c + std::polar(std::abs(P - c), std::arg(N - c)) : C(P.real(), N.imag());
        }
        const double len = std::abs(N - K);
        const C u = len > 1e-6 ? (N - K) / len : circ ? std::polar(1.0, std::arg(N - c)) : C(1, 0);
        const C nrm(u.imag(), -u.real());  // to the left of the branch: above a rectangular one
        struct Cand { double cost; QRectF r; int k; };
        std::vector<Cand> cs;
        for (int k = 0; k < int(opts.size()); ++k) {
            double tw = 0;
            for (const QString& line : opts[k]) tw = std::max(tw, fm.horizontalAdvance(line));
            const double w = std::ceil(tw) + 10, h = std::ceil(fm.height() + (opts[k].size() - 1) * fm.lineSpacing()) + 4;
            const double off = (std::abs(nrm.real()) * w + std::abs(nrm.imag()) * h) / 2 + 3;  // clears the branch line
            // centres along the branch: on it when it is long enough, else ending at
            // the node, starting at the parent's line, or just past the node
            std::vector<std::pair<double, double>> along;
            if (len > w + 8)
                for (double f : {0.5, 0.75, 0.25, 1.0, 0.0}) along.push_back({std::clamp(len * f, w / 2 + 4, len - w / 2 - 4), std::abs(f - 0.5)});
            else
                along = {{len / 2, 0.4}, {len - w / 2 - 4, 0.6}, {w / 2 + 4, 0.8}, {len + w / 2 + 4, 1}};
            for (auto [side, sc] : {std::pair(1.0, 0.0), std::pair(-1.0, 0.3)})
                for (auto [d, ac] : along) {
                    const C q = K + u * d + nrm * (side * off);
                    cs.push_back({sc + ac + 0.12 * k, QRectF(std::round(q.real() - w / 2), std::round(q.imag() - h / 2), w, h), k});
                }
        }
        std::stable_sort(cs.begin(), cs.end(), [](const Cand& a, const Cand& b) { return a.cost < b.cost; });
        for (const Cand& cd : cs)
            if (!blocked(cd.r)) return Lbl{cd.r, opts[cd.k].join('\n'), v.n, false};
        if (!force || cs.empty()) return std::nullopt;
        return Lbl{cs.front().r, opts[cs.front().k].join('\n'), v.n, true};
    };
    std::vector<int> cands;
    for (int i = 0; i < int(items_.size()); ++i) {
        const Item& v = items_[i];
        if (!Layout::hidesKids(v.n) && (v.n == sel || v.n == hov || v.branchPx >= CLADO_MIN_BRANCH)) cands.push_back(i);
    }
    auto priority = [&](const Item& v) { return std::make_tuple(v.n != sel, -lay.weight(v.n), v.depth); };
    std::sort(cands.begin(), cands.end(), [&](int a, int b) { return priority(items_[a]) < priority(items_[b]); });
    std::vector<Lbl> clades;
    if (cands.size() > MAX_CLADE_TRIES) cands.resize(MAX_CLADE_TRIES);
    for (int i : cands) {
        if (int(clades.size()) >= MAX_LABELS) break;
        if (auto l = makeLabel(items_[i], items_[i].n == sel || items_[i].n == hov)) {
            placed.push_back(l->box);
            clades.push_back(*l);
        }
    }

    // paint
    for (const Tip& l : tips) {
        const bool isSel = l.n == sel, isHov = l.n == hov;
        const double ang = l.flip ? l.a + PI : l.a, x0 = l.flip ? -l.w : 0;
        p.save();
        p.translate(l.o);
        p.rotate(ang / DEG);
        if (isSel || isHov) {
            p.setPen(QPen(isSel ? T.accent : T.dim, 1));
            p.setBrush(T.labelBgHover);
            p.drawRoundedRect(QRectF(x0 - 2, -l.h / 2, l.w + 4, l.h), 4, 4);
        }
        p.setFont(l.font);
        p.setPen(isSel ? T.accent : inCut(l.n) ? T.cut : T.fg);
        p.drawText(QRectF(x0 + 2, -l.h / 2, l.w - 4, l.h), (l.flip ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, l.str);
        p.restore();
        labelHits.push_back({l.box, l.n->id, true, l.o, ang, x0 - 2, x0 + l.w + 2, l.h / 2});
    }
    p.setFont(cladeFont);
    for (const Lbl& l : clades) {
        const bool isSel = l.n == sel, isHov = l.n == hov;
        p.setPen(isSel ? QPen(T.accent, 1) : isHov ? QPen(T.dim, 1) : QPen(Qt::NoPen));
        p.setBrush(isHov || l.forced ? T.labelBgHover : T.labelBg);
        p.drawRoundedRect(l.box, 4, 4);
        p.setPen(isSel ? T.accent : inCut(l.n) ? T.cut : T.fg);
        p.drawText(l.box.adjusted(5, 2, -5, -2), Qt::AlignCenter, l.text);
        labelHits.push_back({l.box, l.n->id});
    }
}

// Lets an object handle another's events first; the handler returns true to consume one.
class EventHook : public QObject {
public:
    explicit EventHook(std::function<bool(QObject*, QEvent*)> f) : f_(std::move(f)) {}
protected:
    bool eventFilter(QObject* o, QEvent* e) override { return f_(o, e) || QObject::eventFilter(o, e); }
private:
    std::function<bool(QObject*, QEvent*)> f_;
};

// QDialog::exec(), except that a click outside the box closes it as Esc would,
// one box per click: a box opened from another closes first. Qt drops clicks on
// windows a modal box blocks, so the box is shown non-modal and keeps input from
// the other windows itself.
static int runBox(QDialog& d) {
    static QList<QDialog*> open;
    auto inside = [&d](QObject* o) {
        // Input reaches a window before its widgets, so it is caught there first.
        QWidget* w = o->isWidgetType() ? static_cast<QWidget*>(o) : nullptr;
        if (auto win = qobject_cast<QWindow*>(o))
            for (QWidget* t : QApplication::topLevelWidgets())
                if (t->windowHandle() == win) w = t;
        if (!w) return true;  // not a window or widget: let it be
        for (; w; w = w->parentWidget())
            if (w == &d) return true;
        return false;
    };
    EventHook hook([&](QObject* o, QEvent* e) {
        if (open.isEmpty() || open.last() != &d) return false;
        const QEvent::Type t = e->type();
        if (t == QEvent::Close) {
            // Closing the main window from its title bar: every box is cancelled,
            // as with Esc, and the window closes once they are gone.
            if (!e->spontaneous() || inside(o)) return false;
            for (QDialog* b : QList<QDialog*>(open)) b->reject();
            QPointer<QObject> win(o);
            QTimer::singleShot(0, qApp, [win] {
                if (auto w = qobject_cast<QWindow*>(win.data())) w->close();
                else if (auto w = qobject_cast<QWidget*>(win.data())) w->close();
            });
            return true;
        }
        switch (t) {
        case QEvent::MouseButtonPress: case QEvent::MouseButtonRelease: case QEvent::MouseButtonDblClick:
        case QEvent::MouseMove: case QEvent::Wheel: case QEvent::KeyPress: case QEvent::KeyRelease:
        case QEvent::ShortcutOverride: case QEvent::ContextMenu: case QEvent::DragEnter: case QEvent::Drop:
        case QEvent::TouchBegin: case QEvent::TouchUpdate: case QEvent::TouchEnd:
        case QEvent::TabletPress: case QEvent::TabletMove: case QEvent::TabletRelease:
            break;
        default:
            return false;
        }
        if (QApplication::activePopupWidget() || inside(o)) return false;
        // A touch or pen press also arrives again as a mouse press: one close for both.
        static QElapsedTimer last;
        if ((t == QEvent::MouseButtonPress || t == QEvent::TouchBegin || t == QEvent::TabletPress)
            && (!last.isValid() || last.elapsed() > 50)) {
            last.start();
            // What Esc does, done directly: a key sent to a box that is not the
            // active window (as under dwm) would go on to the main window.
            auto mb = qobject_cast<QMessageBox*>(&d);
            if (mb && mb->escapeButton()) mb->escapeButton()->click();
            else d.reject();
        }
        return true;  // the rest of the app waits for the box, as with exec()
    });
    d.setModal(false);
    open.append(&d);
    qApp->installEventFilter(&hook);
    QEventLoop loop;
    QObject::connect(&d, &QDialog::finished, &loop, &QEventLoop::quit);
    d.show();
    d.activateWindow();
    if (d.isVisible()) loop.exec(QEventLoop::DialogExec);
    qApp->removeEventFilter(&hook);
    open.removeAll(&d);
    if (!open.isEmpty()) open.last()->activateWindow();
    return d.result();
}

// ----------------------------------------------------------- pictures ---
// Pictures are kept in the file with the notes, so they are scaled to at most
// IMAGE_MAX_SIDE px and stored as JPEG, or as PNG when they have transparency.
static QString imageToDataUrl(QImage img) {
    if (img.isNull()) return {};
    if (std::max(img.width(), img.height()) > IMAGE_MAX_SIDE)
        img = img.scaled(IMAGE_MAX_SIDE, IMAGE_MAX_SIDE, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    bool alpha = false;
    if (img.hasAlphaChannel()) {
        const QImage a = img.convertToFormat(QImage::Format_ARGB32);
        for (int y = 0; y < a.height() && !alpha; ++y) {
            const QRgb* row = reinterpret_cast<const QRgb*>(a.constScanLine(y));
            for (int x = 0; x < a.width(); ++x)
                if (qAlpha(row[x]) < 255) { alpha = true; break; }
        }
    }
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    const bool ok = alpha ? img.save(&buf, "PNG") : img.convertToFormat(QImage::Format_RGB32).save(&buf, "JPG", IMAGE_QUALITY);
    if (!ok) return {};
    return QString("data:image/%1;base64,").arg(alpha ? "png" : "jpeg") + QString::fromLatin1(bytes.toBase64());
}

static QImage imageFromDataUrl(const QString& url) {
    return QImage::fromData(QByteArray::fromBase64(url.mid(url.indexOf(',') + 1).toLatin1()));
}

// Pictures in dropped or pasted data: image files, or the image itself.
static bool mimeHasImages(const QMimeData* m) {
    if (!m) return false;
    if (m->hasImage()) return true;
    for (const QUrl& u : m->urls())
        if (u.isLocalFile() && !QImageReader::imageFormat(u.toLocalFile()).isEmpty()) return true;
    return false;
}
static QList<QImage> imagesFromMime(const QMimeData* m) {
    QList<QImage> out;
    for (const QUrl& u : m->urls())
        if (u.isLocalFile())
            if (QImage img(u.toLocalFile()); !img.isNull()) out << img;
    if (out.isEmpty() && m->hasImage()) out << qvariant_cast<QImage>(m->imageData());
    return out;
}

// A row of thumbnails; clicking one opens it.
// A round mark in a corner: a little white x in a black circle on thumbnails,
// a larger black mark in a translucent grey circle in the viewer.
static QToolButton* roundButton(QWidget* parent, const QString& text, int size, const char* colours) {
    auto b = new QToolButton(parent);
    b->setText(text);
    b->setFixedSize(size, size);
    b->setCursor(Qt::PointingHandCursor);
    b->setStyleSheet(QString("QToolButton { %1 border: none; border-radius: %2px; padding: 0; font-size: %3px; font-weight: bold; }")
                         .arg(colours).arg(size / 2).arg(size * 2 / 3));
    return b;
}

// carousel: one row that scrolls sideways (also with an ordinary mouse wheel).
static QListWidget* thumbnailList(bool carousel = false) {
    auto list = new QListWidget;
    list->setViewMode(QListView::IconMode);
    list->setFlow(QListView::LeftToRight);
    list->setWrapping(!carousel);
    list->setProperty("carousel", carousel);
    if (carousel) {
        list->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        auto wheel = new EventHook([list](QObject*, QEvent* e) {
            if (e->type() != QEvent::Wheel) return false;
            const QPoint d = static_cast<QWheelEvent*>(e)->angleDelta();
            if (d.x() || !d.y()) return false;
            list->horizontalScrollBar()->setValue(list->horizontalScrollBar()->value() - d.y());
            return true;
        });
        wheel->setParent(list);
        list->viewport()->installEventFilter(wheel);
        // Arrows on the middle of each edge, shown while the row can scroll that
        // way; each moves it by one picture, lining the next (or previous) one up
        // with the start.
        const char* grey = "background: rgba(128, 128, 128, 160); color: black;";
        QToolButton* back = roundButton(list, "‹", 24, grey);
        QToolButton* next = roundButton(list, "›", 24, grey);
        back->setToolTip("Previous picture");
        next->setToolTip("Next picture");
        QScrollBar* bar = list->horizontalScrollBar();
        auto place = [list, back, next, bar] {
            const QRect v = list->viewport()->geometry();
            const int y = v.top() + (v.height() - back->height()) / 2;
            back->move(v.left() + 4, y);
            next->move(v.right() - 3 - next->width(), y);
            back->setVisible(bar->value() > bar->minimum());
            next->setVisible(bar->value() < bar->maximum());
            back->raise();
            next->raise();
        };
        QObject::connect(bar, &QScrollBar::valueChanged, list, place);
        QObject::connect(bar, &QScrollBar::rangeChanged, list, place);
        auto resized = new EventHook([place](QObject*, QEvent* e) {
            if (e->type() == QEvent::Resize || e->type() == QEvent::Show) place();
            return false;
        });
        resized->setParent(list);
        list->installEventFilter(resized);
        auto step = [list, bar](int dir) {
            // A picture lined up with the row's start is at x = 0 (the first one at
            // the spacing, before anything has scrolled).
            const int pad = list->spacing();
            int to = dir > 0 ? bar->maximum() : bar->minimum();
            for (int i = 0; i < list->count(); ++i) {
                const int x = list->visualItemRect(list->item(i)).left();
                if (dir > 0 && x > pad + 1) { to = bar->value() + x; break; }
                if (dir < 0 && x < -1) to = bar->value() + x;
            }
            if (to <= pad) to = bar->minimum();
            auto anim = new QPropertyAnimation(bar, "value", bar);
            anim->setDuration(180);
            anim->setEndValue(std::clamp(to, bar->minimum(), bar->maximum()));
            anim->start(QAbstractAnimation::DeleteWhenStopped);
        };
        QObject::connect(back, &QToolButton::clicked, list, [step] { step(-1); });
        QObject::connect(next, &QToolButton::clicked, list, [step] { step(1); });
    }
    list->setResizeMode(QListView::Adjust);
    list->setMovement(QListView::Static);
    list->setSelectionMode(QAbstractItemView::NoSelection);
    list->setSpacing(4);
    return list;
}

// Thumbnails of `images`: clicking one calls open(i), its corner x remove(i).
static void fillThumbnails(QListWidget* list, const QStringList& images,
                           const std::function<void(int)>& open, const std::function<void(int)>& remove) {
    constexpr int W = 96, H = 72, PAD = 4, X = 18;
    list->clear();
    for (int i = 0; i < images.size(); ++i) {
        auto item = new QListWidgetItem(list);
        item->setSizeHint(QSize(W + 2 * PAD, H + 2 * PAD));
        auto cell = new QWidget;
        auto pic = new QLabel(cell);
        const QPixmap px = QPixmap::fromImage(imageFromDataUrl(images[i]).scaled(W, H, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        pic->setPixmap(px);
        pic->setGeometry(PAD + (W - px.width()) / 2, PAD + (H - px.height()) / 2, px.width(), px.height());
        pic->setCursor(Qt::PointingHandCursor);
        pic->setToolTip("View this picture");
        auto click = new EventHook([open, i](QObject*, QEvent* e) {
            if (e->type() != QEvent::MouseButtonRelease || static_cast<QMouseEvent*>(e)->button() != Qt::LeftButton) return false;
            open(i);
            return true;
        });
        click->setParent(pic);
        pic->installEventFilter(click);
        QToolButton* x = roundButton(cell, "×", X, "background: black; color: white;");
        x->setToolTip("Remove this picture");
        x->move(pic->geometry().right() - X - 1, pic->geometry().top() + 3);
        // Removing refills the list, which deletes this button: do it once its click is over.
        QObject::connect(x, &QToolButton::clicked, list, [list, remove, i] { QTimer::singleShot(0, list, [remove, i] { remove(i); }); });
        list->setItemWidget(item, cell);
    }
    list->setVisible(!images.isEmpty());
    // Tall enough for the rows the thumbnails fill at the current width, up to
    // two; beyond that the list scrolls.
    const int cellW = W + 2 * PAD + 2 * list->spacing(), cellH = H + 2 * PAD + 2 * list->spacing();
    if (list->property("carousel").toBool()) {  // one row, plus room for its scroll bar
        list->setFixedHeight(cellH + list->horizontalScrollBar()->sizeHint().height() + 2 * list->frameWidth() + 4);
        return;
    }
    const int perRow = std::max(1, (list->width() - 2 * list->frameWidth()) / cellW);
    const int rows = std::min(2, int(images.size() + perRow - 1) / perRow);
    list->setFixedHeight(rows * cellH + 2 * list->frameWidth() + 4);
}

// Shows the pictures get() one at a time from `start`, scaled to the window.
// A grey round x on the picture's corner (or Esc) closes it; with several
// pictures, round arrows on its sides (or the arrow keys) step through them.
static void showPictures(QWidget* parent, const std::function<QStringList()>& get, int start) {
    QDialog dlg(parent);
    dlg.setWindowTitle("Picture");
    auto img = new QLabel;
    img->setAlignment(Qt::AlignCenter);
    img->setMinimumSize(1, 1);
    img->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);  // the picture follows the window, not the reverse
    auto caption = new QLabel;
    caption->setAlignment(Qt::AlignCenter);
    caption->setStyleSheet(colorCss(T.dim));
    const char* grey = "background: rgba(128, 128, 128, 140); color: black;";
    QToolButton* close = roundButton(&dlg, "×", 30, grey);  // on the box's corner
    QToolButton* prev = roundButton(img, "‹", 30, grey);
    QToolButton* next = roundButton(img, "›", 30, grey);
    close->setToolTip("Close (Esc)");
    prev->setToolTip("Previous (←)");
    next->setToolTip("Next (→)");
    auto v = new QVBoxLayout(&dlg);
    v->addWidget(img, 1);
    v->addWidget(caption);
    int i = start;
    QPixmap px;
    auto fit = [&] {  // the picture as large as the window allows, its arrows on it
        if (px.isNull()) return;
        const double dpr = img->devicePixelRatioF();
        QPixmap shown = px.scaled(img->size() * dpr, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        shown.setDevicePixelRatio(dpr);
        img->setPixmap(shown);
        const QSizeF s = shown.deviceIndependentSize();
        const double x0 = (img->width() - s.width()) / 2, y0 = (img->height() - s.height()) / 2;
        close->move(dlg.width() - close->width() - 6, 6);
        close->raise();
        prev->move(int(x0 + 6), int(y0 + s.height() / 2 - 15));
        next->move(int(x0 + s.width() - 36), int(y0 + s.height() / 2 - 15));
    };
    EventHook resized([&](QObject*, QEvent* e) { if (e->type() == QEvent::Resize) fit(); return false; });
    img->installEventFilter(&resized);
    auto draw = [&] {
        const QStringList list = get();
        if (list.isEmpty()) return dlg.reject();
        i = std::clamp(i, 0, int(list.size()) - 1);
        px = QPixmap::fromImage(imageFromDataUrl(list[i]));
        fit();
        const bool many = list.size() > 1;
        caption->setText(many ? QString("%1 of %2").arg(i + 1).arg(list.size()) : QString());
        caption->setVisible(many);
        prev->setVisible(many && i > 0);
        next->setVisible(many && i + 1 < list.size());
    };
    QObject::connect(close, &QToolButton::clicked, &dlg, &QDialog::reject);
    QObject::connect(prev, &QToolButton::clicked, &dlg, [&] { --i; draw(); });
    QObject::connect(next, &QToolButton::clicked, &dlg, [&] { ++i; draw(); });
    QObject::connect(new QShortcut(Qt::Key_Left, &dlg), &QShortcut::activated, &dlg, [&] { if (prev->isVisible()) prev->click(); });
    QObject::connect(new QShortcut(Qt::Key_Right, &dlg), &QShortcut::activated, &dlg, [&] { if (next->isVisible()) next->click(); });
    draw();
    // 1.5 times the edit box's area, centred on it: opened from one, it covers it
    // (hiding it would end its edit), so closing the viewer brings the edit box
    // back. Kept within the screen.
    const double k = std::sqrt(PIC_AREA);
    auto box = qobject_cast<QDialog*>(parent->window());
    const QRect from = box ? box->geometry() : QRect(QPoint(), QSize(560, 420)).translated(parent->window()->geometry().center() - QPoint(280, 210));
    QRect r(QPoint(), (QSizeF(from.size()) * k).toSize());
    r.moveCenter(from.center());
    if (QScreen* sc = parent->screen()) {
        const QRect avail = sc->availableGeometry();
        r.setSize(r.size().boundedTo(avail.size()));
        r.moveLeft(std::clamp(r.left(), avail.left(), avail.right() - r.width() + 1));
        r.moveTop(std::clamp(r.top(), avail.top(), avail.bottom() - r.height() + 1));
    }
    dlg.setGeometry(r);
    runBox(dlg);
}

// --------------------------------------------------------- info panel ---
// Side panel: clade search plus details and actions for the selected clade.
class InfoPanel : public QWidget {
    Q_OBJECT
public:
    InfoPanel(const Model* m, const QList<QAction*>& acts) : model(m) {
        search->setPlaceholderText("Search clades by name…  (Ctrl+F)");
        search->setClearButtonEnabled(true);
        search->installEventFilter(this);
        results->setMaximumHeight(180);
        results->hide();
        QFont f = title->font();
        f.setPointSize(16);
        f.setBold(true);
        title->setFont(f);
        title->setWordWrap(true);
        crumbs->setWordWrap(true);
        crumbs->setTextFormat(Qt::RichText);
        meta->setWordWrap(true);
        meta->setTextInteractionFlags(Qt::TextSelectableByMouse);
        kids->setMaximumHeight(160);
        up->setFlat(true);
        info->setPlaceholderText("(no info — press E, double-click the node, or click 'Edit')");
        info->setOpenExternalLinks(true);  // web addresses in the info open in the browser
        empty->setWordWrap(true);
        setAcceptDrops(true);

        auto grid = new QGridLayout;
        for (int i = 0; i < acts.size(); ++i) {
            auto b = new QToolButton;
            b->setDefaultAction(acts[i]);
            b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            b->setMinimumHeight(30);
            grid->addWidget(b, i / 2, i % 2);
        }
        auto nv = new QVBoxLayout(nodeBox);
        nv->setContentsMargins(0, 6, 0, 0);
        nv->addWidget(crumbs);
        nv->addWidget(title);
        nv->addWidget(meta);
        nv->addLayout(grid);
        nv->addWidget(new QLabel("Subclades:"));
        nv->addWidget(kids);
        nv->addWidget(up);
        nv->addWidget(new QLabel("Info:"));
        nv->addWidget(info, 1);
        nv->addWidget(new QLabel("Pictures:"));
        nv->addWidget(pics);
        auto v = new QVBoxLayout(this);
        v->addWidget(search);
        v->addWidget(results);
        v->addWidget(nodeBox, 1);
        v->addWidget(empty, 1, Qt::AlignTop);

        connect(search, &QLineEdit::textChanged, this, [this] { runSearch(); });
        connect(results, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) { choose(it); });
        connect(kids, &QListWidget::itemClicked, this,
                [this](QListWidgetItem* it) { emit selectRequested(it->data(Qt::UserRole).toString()); });
        connect(up, &QPushButton::clicked, this, [this] { emit selectRequested(upId); });
        connect(crumbs, &QLabel::linkActivated, this, [this](const QString& link) {
            if (link != "more") return emit selectRequested(link);
            crumbsOpen = shownId;
            if (const Node* n = model->find(shownId)) setCrumbs(n);
        });
        restyle();
        clearNode();
    }

    void restyle() {
        title->setStyleSheet(colorCss(T.accent));
        meta->setStyleSheet(colorCss(T.dim));
        empty->setStyleSheet(colorCss(T.dim));
        up->setStyleSheet("text-align:left; " + colorCss(T.link));
        if (const Node* n = model->find(shownId); n && nodeBox->isVisible()) setCrumbs(n);
    }

    void focusSearch() { search->setFocus(); search->selectAll(); }
    void clearNode() { nodeBox->hide(); empty->show(); }

    void setNode(const Node* n) {
        empty->hide();
        nodeBox->show();
        shownId = n->id;
        setCrumbs(n);
        title->setText(n->name);
        meta->setText(QString("Depth: %1\nParent: %2\nDirect subclades: %3\nTotal descendants: %4\nID: %5")
                          .arg(n->depth()).arg(n->parent ? n->parent->name : "— (root)")
                          .arg(n->kids.size()).arg(n->countDesc()).arg(n->id));
        kids->clear();
        for (auto& k : n->kids) (new QListWidgetItem("› " + k->name, kids))->setData(Qt::UserRole, k->id);
        upId = n->parent ? n->parent->id : QString();
        up->setVisible(n->parent);
        if (n->parent) up->setText("‹ up to " + n->parent->name);
        if (n->info.isEmpty()) info->clear();  // keeps the placeholder
        else info->setHtml(linkified(n->info, T.link));
        if (n->images != shownImages)
            fillThumbnails(pics, shownImages = n->images, [this](int i) { emit pictureOpened(i); }, [this](int i) { emit pictureRemoved(i); });
    }

    // The clades above n, root first; a long trail folds its middle into a "…"
    // link that unfolds it.
    void setCrumbs(const Node* n) {
        std::vector<const Node*> path;
        for (const Node* a = n->parent; a; a = a->parent) path.insert(path.begin(), a);
        if (crumbsOpen != n->id) crumbsOpen.clear();
        const bool fold = crumbsOpen.isEmpty() && path.size() > 6;
        const QString link = QString("<a href=\"%1\" style=\"color:%2; text-decoration:none\">%3</a>");
        QStringList parts;
        for (size_t i = 0; i < path.size(); ++i) {
            if (fold && i == 1) {
                parts << link.arg("more", T.link.name(), "…");
                i = path.size() - 5;
                continue;
            }
            parts << link.arg(path[i]->id, T.link.name(), path[i]->name.toHtmlEscaped());
        }
        crumbs->setText(parts.join(QString(" <span style=\"%1\">›</span> ").arg(colorCss(T.dim))));
        crumbs->setVisible(!path.empty());
    }

    // Case-insensitive substring match, ranked exact > prefix > word start > anywhere,
    // then by name length and alphabetically.
    void runSearch() {
        results->clear();
        const QString q = search->text().trimmed();
        if (q.isEmpty() || !model->root()) return results->hide();
        struct Hit { int rank; const Node* n; };
        std::vector<Hit> hits;
        model->root()->walk([&](const Node* n) {
            const int i = n->name.indexOf(q, 0, Qt::CaseInsensitive);
            if (i < 0) return;
            hits.push_back({n->name.compare(q, Qt::CaseInsensitive) == 0 ? 0
                            : i == 0                                     ? 1
                            : !n->name[i - 1].isLetterOrNumber()         ? 2 : 3, n});
        });
        auto key = [](const Hit& h) { return std::make_tuple(h.rank, h.n->name.size(), h.n->name.toLower()); };
        std::stable_sort(hits.begin(), hits.end(), [&](const Hit& a, const Hit& b) { return key(a) < key(b); });

        auto addRow = [&](const QString& text, const QString& id) {  // rows without an id are inert
            auto it = new QListWidgetItem(text, results);
            if (id.isEmpty()) it->setFlags(Qt::NoItemFlags);
            else it->setData(Qt::UserRole, id);
        };
        if (hits.empty()) addRow("(no matches)", {});
        for (size_t i = 0; i < std::min(hits.size(), size_t(MAX_SEARCH)); ++i) {
            const Node* n = hits[i].n;
            addRow(n->name + (n->parent ? "   · in " + n->parent->name : QString()), n->id);
        }
        if (hits.size() > size_t(MAX_SEARCH))
            addRow(QString("… %1 more — refine the search").arg(hits.size() - MAX_SEARCH), {});
        if (!hits.empty()) results->setCurrentRow(0);
        results->show();
    }

signals:
    void selectRequested(const QString& id);
    void searchChosen(const QString& id);
    void picturesDropped(const QList<QImage>& images);  // onto the panel: for the shown clade
    void pictureOpened(int index);
    void pictureRemoved(int index);

protected:
    void dragEnterEvent(QDragEnterEvent* e) override {
        if (nodeBox->isVisible() && mimeHasImages(e->mimeData())) e->acceptProposedAction();
    }
    void dropEvent(QDropEvent* e) override {
        if (!nodeBox->isVisible()) return;
        if (const auto imgs = imagesFromMime(e->mimeData()); !imgs.isEmpty()) {
            e->acceptProposedAction();
            emit picturesDropped(imgs);
        }
    }

    // Up/Down/Enter in the search box drive the result list; Esc clears it.
    // Claiming these as ShortcutOverride stops the window's single-key
    // shortcuts (navigation, deselect) from firing while typing.
    bool eventFilter(QObject* o, QEvent* e) override {
        if (o != search || (e->type() != QEvent::ShortcutOverride && e->type() != QEvent::KeyPress))
            return QWidget::eventFilter(o, e);
        const int key = static_cast<QKeyEvent*>(e)->key();
        const bool enter = key == Qt::Key_Return || key == Qt::Key_Enter;
        if (!(key == Qt::Key_Up || key == Qt::Key_Down || enter || (key == Qt::Key_Escape && !search->text().isEmpty())))
            return QWidget::eventFilter(o, e);
        e->accept();
        if (e->type() == QEvent::ShortcutOverride) return true;
        const int n = results->count();
        if (key == Qt::Key_Escape) search->clear();
        else if (key == Qt::Key_Down && n) results->setCurrentRow(std::min(n - 1, results->currentRow() + 1));
        else if (key == Qt::Key_Up && n) results->setCurrentRow(std::max(0, results->currentRow() - 1));
        else if (enter) choose(results->currentItem());
        return true;
    }

private:
    const Model* model;
    QLineEdit* search = new QLineEdit;
    QListWidget* results = new QListWidget;
    QWidget* nodeBox = new QWidget;
    QLabel* crumbs = new QLabel;
    QLabel* title = new QLabel;
    QLabel* meta = new QLabel;
    QLabel* empty = new QLabel("No clade selected — click a node, or search above.");
    QListWidget* kids = new QListWidget;
    QPushButton* up = new QPushButton;
    QTextBrowser* info = new QTextBrowser;
    QListWidget* pics = thumbnailList();
    QStringList shownImages;
    QString upId, shownId, crumbsOpen;  // crumbsOpen: the clade whose trail is unfolded

    void choose(QListWidgetItem* it) {
        if (!it) return;
        if (const QString id = it->data(Qt::UserRole).toString(); !id.isEmpty()) emit searchChosen(id);
    }
};

// Lets a dialog handle keys in a child widget before the widget does
// (Tab, Enter, arrows). The handler returns true to consume the key.
class KeyHook : public QObject {
public:
    explicit KeyHook(std::function<bool(QKeyEvent*)> f) : f_(std::move(f)) {}
protected:
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() == QEvent::KeyPress && f_(static_cast<QKeyEvent*>(e))) return true;
        return QObject::eventFilter(o, e);
    }
private:
    std::function<bool(QKeyEvent*)> f_;
};

// The pictures of a clade being edited: thumbnails with Add and Remove, and
// pictures dropped anywhere on its dialog or pasted into its text fields.
class PicStrip : public QWidget {
public:
    QStringList images;

    PicStrip(QDialog* dlg, const QStringList& start, std::initializer_list<QWidget*> edits) : images(start) {
        auto add = new QPushButton("Add pictures…");
        auto hint = new QLabel("or drop or paste them here");
        hint->setStyleSheet(colorCss(T.dim));
        auto row = new QHBoxLayout;
        row->addWidget(add);
        row->addWidget(hint, 1);
        auto v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        v->addWidget(list);
        v->addLayout(row);
        connect(add, &QPushButton::clicked, this, [this] {
            QList<QImage> imgs;
            for (const QString& p : QFileDialog::getOpenFileNames(this, "Add pictures", {}, "Images (*.png *.jpg *.jpeg *.gif *.bmp *.webp)"))
                if (QImage img(p); !img.isNull()) imgs << img;
            addImages(imgs);
        });
        refill();
        connect(list->horizontalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int max) {
            if (toEnd) list->horizontalScrollBar()->setValue(max);
        });
        // The text fields would take a dropped file as text, so drops go to the dialog.
        dlg->setAcceptDrops(true);
        dlg->installEventFilter(&hook);
        for (QWidget* w : edits) {
            w->setAcceptDrops(false);
            w->installEventFilter(&hook);
        }
        this->dlg = dlg;
    }

    void addImages(const QList<QImage>& imgs) {
        for (const QImage& img : imgs)
            if (const QString url = imageToDataUrl(img); !url.isEmpty()) images << url;
        // Show what was just added: the row is laid out again in steps, so follow
        // its end for a moment.
        toEnd = true;
        refill();
        QTimer::singleShot(300, this, [this] { toEnd = false; });
    }

    void refill() {
        fillThumbnails(list, images, [this](int i) { showPictures(this, [this] { return images; }, i); },
                       [this](int i) { images.removeAt(i); refill(); });
    }

private:
    QListWidget* list = thumbnailList(true);
    bool toEnd = false;
    QDialog* dlg = nullptr;
    EventHook hook{[this](QObject* o, QEvent* e) {
        switch (e->type()) {
        case QEvent::DragEnter:
        case QEvent::DragMove:
            if (o != dlg || !mimeHasImages(static_cast<QDropEvent*>(e)->mimeData())) return false;
            static_cast<QDropEvent*>(e)->acceptProposedAction();
            return true;
        case QEvent::Drop:
            if (o != dlg || !mimeHasImages(static_cast<QDropEvent*>(e)->mimeData())) return false;
            static_cast<QDropEvent*>(e)->acceptProposedAction();
            addImages(imagesFromMime(static_cast<QDropEvent*>(e)->mimeData()));
            return true;
        case QEvent::KeyPress:
            if (o != dlg && static_cast<QKeyEvent*>(e)->matches(QKeySequence::Paste))
                if (const QMimeData* m = QGuiApplication::clipboard()->mimeData(); mimeHasImages(m)) {
                    addImages(imagesFromMime(m));
                    return true;
                }
            return false;
        default:
            return false;
        }
    }};
};

// ------------------------------------------------------ genealogy view ---
// Family files, where a person can have two parents, are shown and edited in a
// window of their own; the format is that of the web app's family.html:
//   {"format": "treefern-family", "title"?, "about"?, "focus": id,
//    "people": [{id, name, dates?, info, color?, images?, sources?: [{title, url, note?, image?}], group?}, …],
//    "families": [{"parents": [one or two ids], "children": [ids], "kind"?: "Married",
//                  "step"?: true, "likely"?: {parent id: [children]}}, …]}
// Siblings are the other children of a family. "likely": that parent of those
// children is probable but not recorded. "group": a set of grandchildren whose
// own parents are not known. With "about", a note on the whole family, the
// window opens on that note and "focus" is only where the chart is drawn from.
struct Person;
struct Union {  // a couple or single parent, and their children
    std::vector<Person*> parents, kids;
    QString kind;
    bool step = false;
    QHash<QString, QStringList> likely;
    int index = 0;  // in the file's "families"
    bool isLikely(const Person* parent, const Person* child) const;
    Person* mateOf(const Person* p) const {
        for (Person* x : parents)
            if (x != p) return x;
        return nullptr;
    }
};
struct Person {
    QString id, name, info, dates;
    QColor color;
    bool group = false;
    QStringList images;
    struct Source { QString name, url, note; int image; };  // image: which of `images` shows it, or -1
    std::vector<Source> sources;
    std::vector<Union*> birth, own;                    // unions they are a child of, and a parent in
};
bool Union::isLikely(const Person* parent, const Person* child) const { return likely.value(parent->id).contains(child->id); }

class Family {
public:
    static constexpr int MAX_GROUPS = 20;  // nested groups followed, in case they form a loop
    struct Relative { Person* who; bool likely; };
    using Relatives = std::vector<std::pair<QString, std::vector<Relative>>>;  // by heading
    struct Step { Person* who; QString is; };  // what they are to the next person

    QString title, about;
    Person* focus = nullptr;
    std::vector<std::unique_ptr<Person>> people;

    Person* find(const QString& id) const { return byId_.value(id); }

    static bool looksLike(const QJsonObject& top) { return top.value("people").isArray() && top.value("families").isArray(); }

    // The family in a file, or null: with `err` set if it is a family file but cannot be used.
    static std::unique_ptr<Family> load(const QString& path, QString& err) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return nullptr;
        const QJsonObject top = QJsonDocument::fromJson(f.readAll()).object();
        if (!looksLike(top)) return nullptr;
        auto fam = from(top);
        if (!fam) err = "No people in " + path;
        return fam;
    }
    static std::unique_ptr<Family> from(const QJsonObject& top) {  // null if it has no people
        auto fam = std::make_unique<Family>();
        fam->read(top);
        return fam->people.empty() ? nullptr : std::move(fam);
    }

    QJsonObject json;  // what it was read from

    // How many people are linked to p in any way, p included.
    int connected(const Person* p) const {
        QSet<const Person*> seen{p};
        std::vector<const Person*> todo{p};
        for (size_t i = 0; i < todo.size(); ++i)
            for (const auto* unions : {&todo[i]->birth, &todo[i]->own})
                for (const Union* f : *unions)
                    for (const auto* list : {&f->parents, &f->kids})
                        for (const Person* x : *list)
                            if (!seen.contains(x)) { seen.insert(x); todo.push_back(x); }
        return int(todo.size());
    }

    Relatives relatives(const Person* p) const {
        Relatives out;
        std::vector<const Person*> seen{p};
        auto put = [&](const QString& h, const std::vector<Person*>& list, const std::function<bool(Person*)>& likely = {}) {
            for (Person* x : list) {
                auto it = std::find_if(out.begin(), out.end(), [&](auto& e) { return e.first == h; });
                if (it == out.end()) it = out.insert(out.end(), {h, {}});
                auto& v = it->second;
                if (std::none_of(v.begin(), v.end(), [&](const Relative& r) { return r.who == x; })) v.push_back({x, likely && likely(x)});
            }
        };
        auto great = [](int n, const QString& s) { QString t = QString("great-").repeated(n) + s; t[0] = t[0].toUpper(); return t; };
        for (const Union* f : p->birth) {  // through a group, the first named people above
            std::vector<Union*> up{const_cast<Union*>(f)};
            int n = 0;
            while (!up.empty() && up[0]->parents[0]->group && n < MAX_GROUPS) { up = std::vector<Union*>(up[0]->parents[0]->birth); ++n; }
            for (const Union* g : up)
                put(f->step ? "Step-parents" : n ? great(n - 1, "grandparents") : "Parents", g->parents, [&](Person* x) { return !n && g->isLikely(x, p); });
        }
        for (const Union* f : p->own)
            if (Person* m = f->mateOf(p)) put(f->kind.isEmpty() ? "Partner" : f->kind, {m});
        std::function<void(const Union*, int)> down = [&](const Union* f, int n) {
            std::vector<Person*> named;
            for (Person* c : f->kids)
                if (!c->group) named.push_back(c);
            put(p->group ? "Names" : n ? great(n - 1, "grandchildren") : f->step ? "Stepchildren" : "Children", named, [&](Person* c) { return !n && f->isLikely(p, c); });
            for (Person* c : f->kids)
                if (c->group && n < MAX_GROUPS)
                    for (const Union* g : c->own) down(g, n + 1);
        };
        for (const Union* f : p->own) down(f, 0);
        for (const Union* f : p->birth) {
            if (f->step || f->parents[0]->group) continue;
            auto add = [&](const QString& h, const Union* g) {
                std::vector<Person*> list;
                for (Person* c : g->kids)
                    if (!c->group && std::find(seen.begin(), seen.end(), c) == seen.end()) { list.push_back(c); seen.push_back(c); }
                put(h, list);
            };
            add("Siblings", f);
            for (const Person* x : f->parents)
                for (const Union* g : x->own)
                    if (g != f && !g->step) add("Half-siblings", g);
        }
        return out;
    }

    // The shortest way from one person to another, both included; empty if there is none.
    std::vector<Step> path(Person* from, Person* to) const {
        QHash<Person*, Step> prev{{from, {nullptr, {}}}};
        std::vector<Person*> todo{from};
        for (size_t i = 0; i < todo.size() && !prev.contains(to); ++i) {
            Person* x = todo[i];
            auto go = [&](Person* y, const char* is) { if (!prev.contains(y)) { prev[y] = {x, is}; todo.push_back(y); } };
            for (const Union* f : x->birth) for (Person* y : f->parents) go(y, f->step ? "stepchild" : "child");
            for (const Union* f : x->own) for (Person* y : f->kids) go(y, f->step ? "step-parent" : "parent");
            for (const Union* f : x->own) for (Person* y : f->parents) go(y, "partner");
        }
        if (!prev.contains(to)) return {};
        std::vector<Step> out{{to, {}}};
        for (Step s = prev[to]; s.who; s = prev[s.who]) out.insert(out.begin(), s);
        return out;
    }

    // What `p` is to `of`, by descent; empty when no shared ancestor is on record.
    QString kinship(Person* of, Person* p) const {
        using Ups = std::vector<std::pair<Person*, int>>;  // ancestors, nearest first, and how far up
        auto up = [](Person* start) {
            Ups d{{start, 0}};
            for (size_t i = 0; i < d.size(); ++i) {
                const auto [x, n] = d[i];
                for (const Union* f : x->birth)
                    if (!f->step)
                        for (Person* y : f->parents)
                            if (std::none_of(d.begin(), d.end(), [y = y](auto& e) { return e.first == y; })) d.push_back({y, n + 1});
            }
            return d;
        };
        const Ups A = up(of), B = up(p);
        int a = -1, b = -1;
        for (const auto& [x, n] : A)
            for (const auto& [y, m] : B)
                if (x == y && (a < 0 || n + m < a + b)) { a = n; b = m; }
        if (a < 0 || a + b == 0) return {};
        if (a && b)
            for (const Ups* m : {&A, &B})
                for (const auto& [x, n] : *m)
                    if (x != of && x != p && x->group) return "relative";
        auto great = [](int n, const QString& s) {
            if (n < 1) return s;
            QStringList parts = s.split(" or ");
            for (QString& x : parts) x.prepend(n < 3 ? QString("great-").repeated(n) : QString("%1× great-").arg(n));
            return parts.join(" or ");
        };
        if (!b) return a == 1 ? "parent" : great(a - 2, "grandparent");
        if (!a) return b == 1 ? "child" : great(b - 2, "grandchild");
        if (a == 1 && b == 1) return "sibling";
        if (b == 1) return great(a - 2, "aunt or uncle");
        if (a == 1) return great(b - 2, "niece or nephew");
        const int n = std::min(a, b) - 1, r = std::abs(a - b);
        static const QStringList nth{"first", "second", "third", "fourth", "fifth"};
        return (n <= nth.size() ? nth[n - 1] : QString("%1th").arg(n)) + " cousin"
             + (r ? QString(", %1 removed").arg(r == 1 ? QString("once") : r == 2 ? QString("twice") : QString("%1 times").arg(r)) : QString());
    }

    std::vector<Person*> search(const QString& q) const {  // prefix > word start > anywhere, then by name
        std::vector<std::pair<int, Person*>> hits;
        for (auto& p : people)
            if (const int i = p->name.indexOf(q, 0, Qt::CaseInsensitive); i >= 0)
                hits.push_back({i == 0 ? 0 : !p->name[i - 1].isLetterOrNumber() ? 1 : 2, p.get()});
        std::stable_sort(hits.begin(), hits.end(), [](auto& a, auto& b) {
            return a.first != b.first ? a.first < b.first : a.second->name.localeAwareCompare(b.second->name) < 0;
        });
        std::vector<Person*> out;
        for (auto& h : hits) out.push_back(h.second);
        return out;
    }

private:
    std::vector<std::unique_ptr<Union>> unions_;
    QHash<QString, Person*> byId_;

    std::vector<Person*> list(const QJsonValue& v) const {  // known people, each once
        std::vector<Person*> out;
        for (const auto& x : v.toArray())
            if (Person* p = find(x.toString()); p && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
        return out;
    }

    void read(const QJsonObject& top) {
        json = top;
        title = top.value("title").toString();
        about = top.value("about").toString();
        for (const auto& v : top.value("people").toArray()) {
            const QJsonObject o = v.toObject();
            const QString id = o.value("id").toString();
            if (id.isEmpty() || byId_.contains(id)) continue;
            auto p = std::make_unique<Person>();
            p->id = id;
            p->name = o.value("name").toString();
            if (p->name.isEmpty()) p->name = "Unnamed";
            p->info = o.value("info").toString();
            p->dates = o.value("dates").toString();
            p->group = o.value("group").toBool();
            const QString c = Model::readColor(o.value("color").toString());
            p->color = QColor(c.isEmpty() ? QString("#8f96a3") : c);
            p->images = Model::readImages(o.value("images"));
            for (const auto& s : o.value("sources").toArray()) {
                const QString url = s.toObject().value("url").toString(), name = s.toObject().value("title").toString();
                if (url.startsWith("http://") || url.startsWith("https://")) p->sources.push_back({name.isEmpty() ? url : name, url, s.toObject().value("note").toString(), s.toObject().value("image").toInt(-1)});
            }
            byId_[id] = p.get();
            people.push_back(std::move(p));
        }
        int index = -1;
        for (const auto& v : top.value("families").toArray()) {
            const QJsonObject o = v.toObject();
            auto u = std::make_unique<Union>();
            u->index = ++index;
            u->parents = list(o.value("parents"));
            if (u->parents.size() > 2) u->parents.resize(2);
            for (Person* c : list(o.value("children")))
                if (std::find(u->parents.begin(), u->parents.end(), c) == u->parents.end()) u->kids.push_back(c);
            if (u->parents.empty() || u->parents.size() + u->kids.size() < 2) continue;
            u->kind = o.value("kind").toString();
            u->step = o.value("step").toBool();
            const QJsonObject likely = o.value("likely").toObject();
            for (auto it = likely.begin(); it != likely.end(); ++it)
                for (const auto& c : it.value().toArray()) u->likely[it.key()] << c.toString();
            for (Person* p : u->parents) p->own.push_back(u.get());
            for (Person* c : u->kids) c->birth.push_back(u.get());
            unions_.push_back(std::move(u));
        }
        if (!people.empty()) focus = byId_.value(top.value("focus").toString(), people.front().get());
    }
};

// Changes to a family file, made on its JSON so that whatever TreeFern does not
// know about is kept. Each returns an error, or nothing when it is done.
class FamilyEdit {
public:
    QJsonObject top;

    explicit FamilyEdit(QJsonObject t) : top(std::move(t)) {}

    static QJsonObject blank(const QString& title, const QString& firstPerson) {
        const QString id = newId();
        QJsonObject o{{"format", "treefern-family"}, {"focus", id}, {"families", QJsonArray()},
                      {"people", QJsonArray{QJsonObject{{"id", id}, {"name", firstPerson}, {"info", ""}}}}};
        if (!title.isEmpty()) o["title"] = title;
        return o;
    }

    QJsonObject person(const QString& id) const {
        const int i = at(id);
        return i < 0 ? QJsonObject() : top.value("people").toArray()[i].toObject();
    }
    bool setPerson(const QJsonObject& o) {
        const int i = at(o.value("id").toString());
        if (i < 0) return false;
        QJsonArray a = top.value("people").toArray();
        a[i] = o;
        top["people"] = a;
        return true;
    }
    void addPerson(const QJsonObject& o) {
        QJsonArray a = top.value("people").toArray();
        a.append(o);
        top["people"] = a;
    }
    static void put(QJsonObject& o, const QString& key, const QJsonValue& v) {  // an empty value removes the key
        const bool empty = v.isNull() || v.isUndefined() || (v.isString() && v.toString().isEmpty())
                        || (v.isArray() && v.toArray().isEmpty()) || (v.isObject() && v.toObject().isEmpty()) || (v.isBool() && !v.toBool());
        if (empty) o.remove(key);
        else o[key] = v;
    }

    // Makes `child` a child of `parents` (one or two), in their existing family if they have one.
    QString addChild(const QStringList& parents, const QString& child, bool step = false) {
        for (const QString& p : parents) {
            if (p == child) return "Someone cannot be their own parent.";
            if (!step && descends(p, child)) return QString("%1 is a descendant of %2, so cannot also be a parent.").arg(name(p), name(child));
        }
        if (at(child) < 0 || std::any_of(parents.begin(), parents.end(), [this](auto& p) { return at(p) < 0; })) return GONE;
        if (!step && birth(child) >= 0) return QString("%1 already has parents here. Use “Remove a link” first to change them.").arg(name(child));
        int f = find(parents, step);
        if (f < 0) {
            QJsonObject o{{"parents", QJsonArray::fromStringList(parents)}, {"children", QJsonArray()}};
            if (step) o["step"] = true;
            f = append(o);
        }
        QJsonObject o = family(f);
        QStringList kids = ids(o, "children");
        if (kids.contains(child)) return QString("%1 is already their child.").arg(name(child));
        o["children"] = QJsonArray::fromStringList(kids << child);
        setFamily(f, o);
        return {};
    }

    // `adopt`: the partner also becomes a parent of the children p has with nobody else recorded.
    QString addPartner(const QString& p, const QString& partner, const QString& kind, bool adopt) {
        if (at(p) < 0 || at(partner) < 0) return GONE;
        if (p == partner) return "Someone cannot be their own partner.";
        if (find({p, partner}, false) >= 0) return QString("%1 and %2 are already partners.").arg(name(p), name(partner));
        const int alone = adopt ? find({p}, false) : -1;
        if (alone >= 0) {
            QJsonObject o = family(alone);
            for (const QString& c : ids(o, "children"))
                if (c == partner || descends(partner, c)) return QString("%1 is a descendant of %2.").arg(name(partner), name(p));
            o["parents"] = QJsonArray{p, partner};
            put(o, "kind", kind);
            setFamily(alone, o);
        } else {
            QJsonObject o{{"parents", QJsonArray{p, partner}}, {"children", QJsonArray()}};
            put(o, "kind", kind);
            append(o);
        }
        return {};
    }

    // `siblings`: also a parent of the other children of the parent already recorded.
    QString addParent(const QString& child, const QString& parent, bool likely, bool siblings) {
        if (at(child) < 0 || at(parent) < 0) return GONE;
        const int f = birth(child);
        QStringList parents = f < 0 ? QStringList() : ids(family(f), "parents");
        if (parents.contains(parent)) return QString("%1 is already a parent of %2.").arg(name(parent), name(child));
        if (parents.size() > 1) return QString("%1 already has two parents. Use “Remove a link” first to change them.").arg(name(child));
        const QStringList kids = f >= 0 && siblings ? ids(family(f), "children") : QStringList{child};
        const QJsonObject was = f < 0 ? QJsonObject() : family(f).value("likely").toObject();
        if (f >= 0)
            for (const QString& c : kids) leave(f, c);
        parents << parent;
        for (const QString& c : kids) {
            if (const QString e = addChild(parents, c); !e.isEmpty()) return e;
            for (const QString& p : parents)
                if ((p == parent && c == child && likely) || was.value(p).toArray().contains(c)) setLikely(p, c, true);
        }
        prune();
        return {};
    }

    void setLikely(const QString& parent, const QString& child, bool on) {
        const int f = birth(child);
        if (f < 0) return;
        QJsonObject o = family(f), l = o.value("likely").toObject();
        QStringList kids = strings(l.value(parent));
        kids.removeAll(child);
        if (on) kids << child;
        put(l, parent, QJsonArray::fromStringList(kids));
        put(o, "likely", l);
        setFamily(f, o);
    }
    void setKind(int f, const QString& kind) {
        QJsonObject o = family(f);
        put(o, "kind", kind);
        setFamily(f, o);
    }

    // Child and parent of family f are no longer linked; the child stays with the other parent.
    void unlinkParent(int f, const QString& parent, const QString& child) {
        QJsonObject o = family(f);
        QStringList others = ids(o, "parents");
        others.removeAll(parent);
        const bool step = o.value("step").toBool(), likely = !others.isEmpty() && strings(o.value("likely").toObject().value(others[0])).contains(child);
        leave(f, child);
        if (!others.isEmpty() && addChild(others, child, step).isEmpty() && likely) setLikely(others[0], child, true);
        prune();
    }
    void removeFamily(int f) {
        QJsonArray a = families();
        a.removeAt(f);
        top["families"] = a;
    }

    void removePerson(const QString& id) {
        QJsonArray people = top.value("people").toArray();
        people.removeAt(at(id));
        top["people"] = people;
        QJsonArray a = families();
        for (int i = 0; i < a.size(); ++i) {
            QJsonObject o = a[i].toObject(), l = o.value("likely").toObject();
            if (!ids(o, "parents").contains(id) && !ids(o, "children").contains(id)) continue;
            for (const char* key : {"parents", "children"}) {
                QStringList v = ids(o, key);
                v.removeAll(id);
                o[key] = QJsonArray::fromStringList(v);
            }
            if (ids(o, "parents").size() < 2) o.remove("kind");
            l.remove(id);
            for (const QString& p : l.keys()) {
                QStringList v = strings(l.value(p));
                v.removeAll(id);
                put(l, p, QJsonArray::fromStringList(v));
            }
            put(o, "likely", l);
            a[i] = o;
        }
        top["families"] = a;
        prune();
    }

    // Written as Python's json.dumps(indent=1) would, with the keys in a readable
    // order, so that files kept in version control change only where they were edited.
    QByteArray toJson() const {
        QByteArray out;
        write(out, top, 0);
        return out + '\n';
    }

private:
    static inline const QString GONE = "That person is no longer in the file.";

    static QStringList strings(const QJsonValue& v) {
        QStringList out;
        for (const auto& x : v.toArray()) out << x.toString();
        return out;
    }
    static QStringList ids(const QJsonObject& family, const char* key) { return strings(family.value(key)); }
    QJsonArray families() const { return top.value("families").toArray(); }
    QJsonObject family(int f) const { return families()[f].toObject(); }
    void setFamily(int f, const QJsonObject& o) {
        QJsonArray a = families();
        a[f] = o;
        top["families"] = a;
    }
    int append(const QJsonObject& o) {
        QJsonArray a = families();
        a.append(o);
        top["families"] = a;
        return int(a.size()) - 1;
    }
    int at(const QString& id) const {
        const QJsonArray a = top.value("people").toArray();
        for (int i = 0; i < a.size(); ++i)
            if (!id.isEmpty() && a[i].toObject().value("id").toString() == id) return i;
        return -1;
    }
    QString name(const QString& id) const { return person(id).value("name").toString("Unnamed"); }
    int find(const QStringList& parents, bool step) const {  // the family with exactly these parents
        const QJsonArray a = families();
        for (int i = 0; i < a.size(); ++i) {
            const QJsonObject o = a[i].toObject();
            const QStringList p = ids(o, "parents");
            if (o.value("step").toBool() == step && p.size() == parents.size()
                && std::all_of(p.begin(), p.end(), [&](auto& x) { return parents.contains(x); })) return i;
        }
        return -1;
    }
    int birth(const QString& child) const {  // the family they were born in, not a step-family
        const QJsonArray a = families();
        for (int i = 0; i < a.size(); ++i)
            if (const QJsonObject o = a[i].toObject(); !o.value("step").toBool() && ids(o, "children").contains(child)) return i;
        return -1;
    }
    bool descends(const QString& who, const QString& from) const {
        const QJsonArray a = families();
        QStringList todo{from};
        for (int i = 0; i < todo.size(); ++i)
            for (const auto& v : a)
                if (const QJsonObject o = v.toObject(); !o.value("step").toBool() && ids(o, "parents").contains(todo[i]))
                    for (const QString& c : ids(o, "children")) {
                        if (c == who) return true;
                        if (!todo.contains(c)) todo << c;
                    }
        return false;
    }
    void leave(int f, const QString& child) {
        QJsonObject o = family(f), l = o.value("likely").toObject();
        QStringList kids = ids(o, "children");
        kids.removeAll(child);
        o["children"] = QJsonArray::fromStringList(kids);
        for (const QString& p : l.keys()) {
            QStringList v = strings(l.value(p));
            v.removeAll(child);
            put(l, p, QJsonArray::fromStringList(v));
        }
        put(o, "likely", l);
        setFamily(f, o);
    }
    void prune() {  // families that no longer link anyone
        QJsonArray a = families();
        for (int i = int(a.size()) - 1; i >= 0; --i) {
            const auto p = ids(a[i].toObject(), "parents").size(), c = ids(a[i].toObject(), "children").size();
            if (!p || p + c < 2) a.removeAt(i);
        }
        top["families"] = a;
    }

    static void write(QByteArray& out, const QJsonValue& v, int depth) {
        static const QStringList ORDER{"format", "title", "about", "focus", "id", "name", "dates", "info", "color", "group", "images",
                                       "sources", "url", "note", "image", "people", "families", "parents", "children", "kind", "step", "likely"};
        const auto line = [&out](int d) { out += '\n'; out += QByteArray(d, ' '); };
        const auto scalar = [](const QJsonValue& x) { return QJsonDocument(QJsonArray{x}).toJson(QJsonDocument::Compact).mid(1).chopped(1); };
        if (v.isObject() && !v.toObject().isEmpty()) {
            const QJsonObject o = v.toObject();
            QStringList keys = o.keys();
            const auto rank = [](const QString& k) { const auto i = ORDER.indexOf(k); return i < 0 ? ORDER.size() : i; };
            std::stable_sort(keys.begin(), keys.end(), [&](auto& a, auto& b) { return rank(a) < rank(b); });
            out += '{';
            for (int i = 0; i < keys.size(); ++i) {
                if (i) out += ',';
                line(depth + 1);
                out += scalar(keys[i]) + ": ";
                write(out, o.value(keys[i]), depth + 1);
            }
            line(depth);
            out += '}';
        } else if (v.isArray() && !v.toArray().isEmpty()) {
            const QJsonArray a = v.toArray();
            out += '[';
            for (int i = 0; i < a.size(); ++i) {
                if (i) out += ',';
                line(depth + 1);
                write(out, a[i], depth + 1);
            }
            line(depth);
            out += ']';
        } else if (v.isObject()) out += "{}";
        else if (v.isArray()) out += "[]";
        else out += scalar(v);
    }
};

// The family chart, in the arrangement of ZoomPast (zoompast.com), with discs:
//  - a couple is side by side, joined by a line, with an M where a marriage is recorded;
//  - a line drops from the middle of it to a bar, and their children hang from the bar;
//  - each person's parents are a smaller couple above them, and so on upwards;
//  - brothers and sisters hang from the same bar, in a grid on the outer side;
//  - anyone with more family than fits is a disc with their own chart inside, which
//    opens on zooming in.
// Keep in step with web/js/zoomchart.js.
struct Block {
    enum Kind { Disc, Line, Mark, Group };
    struct Item {
        Kind kind;
        double x = 0, y = 0, r = 0;
        Person* p = nullptr;     // Disc: who it shows, if anyone
        Person* of = nullptr;    // Disc without a person: whose family is inside
        QString title;
        QPointF a, b;            // Line
        std::shared_ptr<Block> inner;  // Group: drawn at (x, y); Disc: the family inside
        double ix = 0, iy = 0, k = 1;  // inner's place (Disc: from the disc's centre) and scale
    };
    struct Rect { double x0, y0, x1, y1; };
    std::vector<Item> items;
    std::vector<Rect> rects;  // what it covers, for the spacing
    Rect box{0, 0, 0, 0};
};

class ChartBuilder {
public:
    static std::shared_ptr<Block> build(Person* focus) {
        ChartBuilder c;
        auto b = c.household(focus);
        finish(*b);
        return b;
    }

private:
    using Ptr = std::shared_ptr<Block>;
    using Rects = std::vector<Block::Rect>;
    static constexpr double R = 0.5;                // a person's radius
    static constexpr double UP = 0.66;              // size of parents to their child
    static constexpr int LEVELS = 3;                // generations up before they fold into a disc
    static constexpr double MARK = 0.12, GAP = 0.16, DROP = 0.14, BAR = 0.26;
    QSet<const Union*> done;  // unions already drawn, so a loop cannot recur

    bool take(const Union* f) {
        if (done.contains(f)) return false;
        done.insert(f);
        return true;
    }
    bool more(const Person* p) const {
        auto open = [this](const Union* f) { return !done.contains(f); };
        return std::any_of(p->own.begin(), p->own.end(), open) || std::any_of(p->birth.begin(), p->birth.end(), open);
    }

    // ---- block pieces
    static void node(Block& b, Person* p) {
        Block::Item i{Block::Disc};
        i.r = R;
        i.p = p;
        i.title = p->name;
        b.items.push_back(i);
        b.rects.push_back({-R, -R, R, R});
    }
    static void line(Block& b, QPointF p, QPointF q) {
        Block::Item i{Block::Line};
        i.a = p;
        i.b = q;
        b.items.push_back(i);
        b.rects.push_back({std::min(p.x(), q.x()), std::min(p.y(), q.y()), std::max(p.x(), q.x()), std::max(p.y(), q.y())});
    }
    static void add(Block& b, const Ptr& c, double x, double y, double k) {
        Block::Item i{Block::Group};
        i.x = x;
        i.y = y;
        i.k = k;
        i.inner = c;
        b.items.push_back(i);
        for (const auto& r : placed(c->rects, x, y, k)) b.rects.push_back(r);
    }
    static Rects placed(const Rects& rs, double x, double y, double k) {
        Rects out;
        for (const auto& r : rs) out.push_back({x + r.x0 * k, y + r.y0 * k, x + r.x1 * k, y + r.y1 * k});
        return out;
    }
    static bool meet(const Rects& A, const Rects& B, double gap) {
        for (const auto& a : A)
            for (const auto& b : B)
                if (a.x0 < b.x1 + gap && b.x0 < a.x1 + gap && a.y0 < b.y1 + gap && b.y0 < a.y1 + gap) return true;
        return false;
    }
    static void finish(Block& b) {  // every block's bounds, for culling and fitting
        for (auto& i : b.items)
            if (i.inner) finish(*i.inner);
        if (b.rects.empty()) return;
        b.box = b.rects.front();
        for (const auto& r : b.rects)
            b.box = {std::min(b.box.x0, r.x0), std::min(b.box.y0, r.y0), std::max(b.box.x1, r.x1), std::max(b.box.y1, r.y1)};
    }

    // A disc with a block inside, scaled so that a circle round everything in it fits.
    static Ptr disc(Person* p, const QString& title, const Ptr& sub, Person* of = nullptr) {
        struct Circle { double x, y, r; };
        std::vector<Circle> cs;
        std::function<void(const Block&, double, double, double)> visit = [&](const Block& b, double x, double y, double k) {
            for (const auto& i : b.items) {
                if (i.kind == Block::Group) visit(*i.inner, x + i.x * k, y + i.y * k, k * i.k);
                else if (i.kind == Block::Line) for (QPointF q : {i.a, i.b}) cs.push_back({x + q.x() * k, y + q.y() * k, 0});
                else cs.push_back({x + i.x * k, y + i.y * k, i.r * k});
            }
        };
        visit(*sub, 0, 0, 1);
        double x = 0, y = 0;
        auto far = [&] {
            std::pair<double, Circle> m{-1, {0, 0, 0}};
            for (const Circle& c : cs)
                if (const double d = std::hypot(c.x - x, c.y - y) + c.r; d > m.first) m = {d, c};
            return m;
        };
        for (int i = 1; i < 400; ++i) {
            const Circle c = far().second;
            x += (c.x - x) / (i + 1);
            y += (c.y - y) / (i + 1);
        }
        const double k = R * 0.93 / far().first;
        auto b = std::make_shared<Block>();
        Block::Item i{Block::Disc};
        i.r = R;
        i.p = p;
        i.of = of;
        i.title = title;
        i.inner = sub;
        i.k = k;
        i.ix = -x * k;
        i.iy = -y * k;
        b->items.push_back(i);
        b->rects.push_back({-R, -R, R, R});
        return b;
    }

    // ---- arrangement
    Ptr cell(Person* p) {
        if (more(p)) return disc(p, p->name, household(p));
        auto b = std::make_shared<Block>();
        node(*b, p);
        return b;
    }
    Ptr packed(const std::vector<Person*>& list) {  // people whose exact connection is not known: no lines
        auto b = std::make_shared<Block>();
        const int count = int(list.size()), cols = int(std::ceil(std::sqrt(double(count))));
        for (int i = 0; i < count; ++i) {
            const int row = i / cols, n = std::min(cols, count - row * cols);
            add(*b, cell(list[i]), (i % cols - (n - 1) / 2.0) * 1.12, row * 1.12, 1);
        }
        return b;
    }
    // People hanging from a bar at y, in rows of `cols` from x outwards. Further
    // rows are fed by a line down the far side. The bar begins at `from`.
    void grid(Block& b, const std::vector<Person*>& list, double size, int cols, double x, double y, int dir, double from) {
        std::vector<Ptr> cells;
        for (Person* p : list) cells.push_back(cell(p));
        const int count = int(cells.size()), rows = (count + cols - 1) / cols;
        auto at = [&](int j) { return x + dir * (size / 2 + j * (size + GAP)); };
        const double step = size + DROP + GAP, side = at(cols - 1) + dir * (size / 2 + GAP / 2), end = rows > 1 ? side : at(count - 1);
        line(b, {std::min({from, end, at(0)}), y}, {std::max({from, end, at(0)}), y});
        if (rows > 1) line(b, {side, y}, {side, y + (rows - 1) * step});
        for (int i = 0; i < count; ++i) {
            const int row = i / cols, n = std::min(cols, count - row * cols);
            const double cx = at(dir > 0 ? i % cols : n - 1 - i % cols), top = y + row * step;
            if (row && i % cols == 0) line(b, {side, top}, {at(0), top});
            line(b, {cx, top}, {cx, top + DROP});
            add(b, cells[i], cx, top + DROP + size / 2, size);
        }
    }
    // Children centred below (0, 0), clear of what is there already.
    void below(Block& b, const std::vector<Person*>& list, double start) {
        const int n = int(list.size()), cols = n < 6 ? n : n < 11 ? (n + 1) / 2 : (n + 2) / 3;
        const double size = n < 4 ? 0.92 : n < 6 ? 0.8 : 0.7, wide = cols * size + (cols - 1) * GAP;
        const Rects rest = b.rects;
        auto kids = std::make_shared<Block>();
        grid(*kids, list, size, cols, -wide / 2, 0, 1, 0);
        double y = R + BAR;
        while (meet(placed(kids->rects, 0, y, 1), rest, GAP / 2) && y < 30) y += 0.05;
        line(b, {0, start}, {0, y});
        add(b, kids, 0, y, 1);
    }
    // Two people joined by a line with its middle at (0, 0).
    static Ptr couple(const Ptr& l, const Ptr& r, bool married) {
        auto b = std::make_shared<Block>();
        double a = R + MARK + GAP;
        while (meet(placed(l->rects, -a, 0, 1), placed(r->rects, a, 0, 1), GAP) && a < 60) a += 0.05;
        line(*b, {-a + R, 0}, {a - R, 0});
        add(*b, l, -a, 0, 1);
        add(*b, r, a, 0, 1);
        if (married) {
            Block::Item m{Block::Mark};
            m.r = MARK;
            b->items.push_back(m);
        }
        return b;
    }
    static bool married(const Union* f) { return f->kind == "Married"; }

    // A person at (0, 0). Other partners are beside them on the outer side (-1
    // left, 1 right), brothers and sisters beyond those, and their parents above.
    Ptr person(Person* p, int side, int level) {
        auto b = std::make_shared<Block>();
        node(*b, p);
        double edge = R;
        for (const Union* f : p->own) {
            if (!take(f)) continue;
            constexpr double q = 0.74;
            Person* mate = f->mateOf(p);
            Ptr inner = mate ? person(mate, 1, 0) : f->kids.empty() ? nullptr : packed(f->kids);
            if (!inner) continue;
            if (mate && !f->kids.empty()) below(*inner, f->kids, R);
            const bool single = mate && inner->items.size() == 1 && inner->items[0].kind == Block::Disc;
            line(*b, {side * edge, 0}, {side * (edge + 0.2), 0});
            add(*b, single ? inner : disc(mate, mate ? mate->name : f->step ? "Stepchildren" : "Other children", inner, p), side * (edge + 0.2 + q / 2), 0, q);
            edge += 0.2 + q;
        }
        const Union* f = nullptr;
        for (const Union* u : p->birth)
            if (take(u)) { f = u; break; }
        if (!f) return b;
        std::vector<Person*> sibs;
        for (Person* c : f->kids)
            if (c != p) sibs.push_back(c);
        const double bar = -(R + BAR);
        auto part = [&](Person* x, int s) { return level + 1 < LEVELS ? person(x, s, level + 1) : cell(x); };
        const bool two = f->parents.size() > 1;
        const Ptr l = part(f->parents[0], two ? -1 : side), r = two ? part(f->parents[1], 1) : nullptr;
        const Ptr over = r ? couple(l, r, married(f)) : l;
        double x = 0;
        if (!sibs.empty()) {
            const int n = int(sibs.size());
            const double size = n < 2 ? 0.8 : n < 5 ? 0.66 : 0.54, start = side * (edge + GAP * 1.5);
            x = (start + side * size / 2) / 2;
            grid(*b, sibs, size, n < 3 ? 1 : n < 7 ? 2 : 3, start, bar, side, 0);
        }
        // Nothing above may hang down to the line that joins this person to their partner.
        Rects rest = b->rects;
        rest.push_back(side > 0 ? Block::Rect{-60, -MARK, 0, 60} : Block::Rect{0, -MARK, 60, 60});
        double y = bar - BAR - R * UP;
        while (meet(placed(over->rects, x, y, UP), rest, GAP) && y > -30) y -= 0.05;
        line(*b, {0, -R}, {0, bar});
        line(*b, {x, bar}, {x, y + (r ? (married(f) ? MARK : 0) : R) * UP});
        add(*b, over, x, y, UP);
        return b;
    }
    // A person with their partner beside them and their children below.
    Ptr household(Person* p) {
        std::vector<const Union*> open;
        for (const Union* f : p->own)
            if (!done.contains(f)) open.push_back(f);
        if (p->group && !open.empty() && std::all_of(p->birth.begin(), p->birth.end(), [this](const Union* f) { return done.contains(f); })) {
            std::vector<Person*> all;
            for (const Union* f : open) {
                take(f);
                all.insert(all.end(), f->kids.begin(), f->kids.end());
            }
            return packed(all);
        }
        if (open.empty()) return person(p, -1, 0);
        auto key = [](const Union* f) { return std::make_tuple(!f->kids.empty(), f->parents.size(), f->kids.size()); };
        std::stable_sort(open.begin(), open.end(), [&](const Union* a, const Union* b) { return key(a) > key(b); });
        const Union* f = open.front();
        take(f);
        Person* mate = f->mateOf(p);
        const Ptr l = person(p, -1, 0), b = mate ? couple(l, person(mate, 1, 0), married(f)) : l;
        if (!f->kids.empty()) below(*b, f->kids, mate ? (married(f) ? MARK : 0) : R);
        return b;
    }
};

class FamilyCanvas : public QWidget {
    Q_OBJECT
public:
    Person* sel = nullptr;

    FamilyCanvas() {
        setMouseTracking(true);
        setFocusPolicy(Qt::ClickFocus);
        setMinimumSize(300, 200);
        flight_.setStartValue(0.0);
        flight_.setEndValue(1.0);
        flight_.setDuration(2 * ANIM_MS);
        connect(&flight_, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) { fly(v.toDouble()); });
    }

    // Shows a chart, or nothing. Call before the family it was built from is freed.
    void setChart(std::shared_ptr<Block> b) {
        flight_.stop();
        block_ = std::move(b);
        where_.clear();
        hits_.clear();
        if (block_) locate(*block_, 0, 0, 1);
        update();
    }
    void fit() {
        flight_.stop();
        fitted_ = true;
        if (block_) cam_ = fitCam(0.87);
        update();
    }
    void goTo(const Person* p) {  // their disc filling the view, or them with the people around
        const auto it = where_.constFind(p);
        if (it == where_.cend()) return;
        const double r = it->r * (it->holds ? 1.04 : 4.6);
        flyTo(view({it->x - r, it->y - r, it->x + r, it->y + r}, 1));
    }
    void zoomBy(double f) { zoomBy(f, QRectF(rect()).center()); }
    // After an edit: keep the view, unless p would be too small to see or off screen.
    void settle(const Person* p) {
        if (fitted_) fit();
        const auto it = where_.constFind(p);
        if (it == where_.cend()) return;
        const QPointF c(cam_.x + it->x * cam_.k, cam_.y + it->y * cam_.k);
        if (it->r * cam_.k < 16 || !rect().contains(c.toPoint())) goTo(p);
    }

signals:
    void picked(Person* p);
    void doubleClicked();
    void contextMenu(Person* p, const QPoint& global);

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), T.bg);
        p.setRenderHint(QPainter::Antialiasing);
        hits_.clear();
        if (block_) paint(p, *block_, cam_.x, cam_.y, cam_.k, 1);
    }
    void resizeEvent(QResizeEvent* e) override {
        if (fitted_) return fit();  // not moved yet: keep the whole tree in view
        if (!e->oldSize().isValid()) return;
        flight_.stop();
        cam_.x += (e->size().width() - e->oldSize().width()) / 2.0;
        cam_.y += (e->size().height() - e->oldSize().height()) / 2.0;
    }
    void mousePressEvent(QMouseEvent* e) override {
        press_ = last_ = e->position();
        drag_ = e->button();
        moved_ = false;
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        const QPointF pos = e->position();
        if (drag_ == Qt::NoButton) {
            const Hit* h = hitAt(pos, 0);
            return setCursor(h && !isOpen(*h) ? Qt::PointingHandCursor : Qt::ArrowCursor);
        }
        moved_ = moved_ || QLineF(pos, press_).length() > 4;
        if (moved_) {
            flight_.stop();
            fitted_ = false;
            cam_.x += pos.x() - last_.x();
            cam_.y += pos.y() - last_.y();
            update();
        }
        last_ = pos;
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        const auto btn = std::exchange(drag_, Qt::NoButton);
        onPerson_ = false;
        if (moved_ || (btn != Qt::LeftButton && btn != Qt::RightButton) || e->button() != btn) return;
        const Hit* found = hitAt(e->position(), 6);
        if (!found || isOpen(*found)) return;
        const Hit h = *found;  // picked() may redraw
        if (btn == Qt::RightButton) {
            emit contextMenu(h.p, e->globalPosition().toPoint());
            return;
        }
        onPerson_ = true;
        emit picked(h.p);
        if (h.holds) {
            const double r = h.r * 1.04;
            flyTo(view({(h.c.x() - r - cam_.x) / cam_.k, (h.c.y() - r - cam_.y) / cam_.k,
                        (h.c.x() + r - cam_.x) / cam_.k, (h.c.y() + r - cam_.y) / cam_.k}, 1));
        } else if (h.r < 34) goTo(h.p);
    }
    void mouseDoubleClickEvent(QMouseEvent* e) override {  // the first click has selected them, and may have moved the view
        if (e->button() == Qt::LeftButton && std::exchange(onPerson_, false)) emit doubleClicked();
    }
    void wheelEvent(QWheelEvent* e) override {
        const bool fast = e->modifiers() & Qt::ShiftModifier;
        double notches = e->angleDelta().y() / 120.0;
        if (notches == 0 && fast) notches = e->angleDelta().x() / 120.0;
        if (notches != 0) zoomBy(std::pow(fast ? FAST_ZOOM_STEP : ZOOM_STEP, notches), e->position());
    }

private:
    struct Cam { double x = 0, y = 0, k = 100; };  // chart point q is at (x, y) + k*q
    struct Place { double x, y, r; bool holds; };
    struct Hit { QPointF c; double r; Person* p; bool holds; };
    struct Row { QString s; int weight; double size, y; };
    struct Label { std::vector<Row> rows; double size = 0; };  // for a disc of radius 1

    std::shared_ptr<Block> block_;
    QHash<const Person*, Place> where_;  // the outer disc, for someone who has one
    std::vector<Hit> hits_;              // discs drawn, outermost first
    QHash<QString, Label> labels_;
    Cam cam_, from_, to_;
    QVariantAnimation flight_;
    bool fitted_ = true, moved_ = false;
    bool onPerson_ = false;  // the last click was on someone
    Qt::MouseButton drag_ = Qt::NoButton;
    QPointF press_, last_;

    void locate(const Block& b, double x, double y, double k) {
        for (const auto& i : b.items) {
            const double cx = x + i.x * k, cy = y + i.y * k;
            if (i.kind == Block::Group) locate(*i.inner, cx, cy, k * i.k);
            else if (i.kind == Block::Disc) {
                if (i.p && !where_.contains(i.p)) where_[i.p] = {cx, cy, i.r * k, bool(i.inner)};
                if (i.inner) locate(*i.inner, cx + i.ix * k, cy + i.iy * k, k * i.k);
            }
        }
    }

    // ---- camera
    Cam view(const Block::Rect& r, double fill) const {
        const double k = std::min(width() * fill / (r.x1 - r.x0), height() * fill / (r.y1 - r.y0));
        return {width() / 2.0 - k * (r.x0 + r.x1) / 2, height() / 2.0 - k * (r.y0 + r.y1) / 2, k};
    }
    Cam fitCam(double fill) const { return view(block_->box, fill); }
    void flyTo(const Cam& to) {
        flight_.stop();
        fitted_ = false;
        from_ = cam_;
        to_ = to;
        flight_.start();
    }
    // Zoom evenly, and move the point in the centre in step with the zoom.
    void fly(double t) {
        if (t >= 1) cam_ = to_;
        else {
            const double cx = width() / 2.0, cy = height() / 2.0, e = t * t * (3 - 2 * t), ratio = to_.k / from_.k, k = from_.k * std::pow(ratio, e);
            const double m = std::abs(ratio - 1) < 0.01 ? e : (1 / from_.k - 1 / k) / (1 / from_.k - 1 / to_.k);
            const double ax = (cx - from_.x) / from_.k, ay = (cy - from_.y) / from_.k, bx = (cx - to_.x) / to_.k, by = (cy - to_.y) / to_.k;
            cam_ = {cx - k * (ax + (bx - ax) * m), cy - k * (ay + (by - ay) * m), k};
        }
        update();
    }
    void zoomBy(double f, QPointF at) {
        if (!block_) return;
        flight_.stop();
        fitted_ = false;
        const double k = std::clamp(cam_.k * f, 0.5 * fitCam(1).k, CAM_MAX_SCALE);
        cam_ = {at.x() - (at.x() - cam_.x) * k / cam_.k, at.y() - (at.y() - cam_.y) * k / cam_.k, k};
        update();
    }

    // ---- hit tests
    static bool isOpen(const Hit& h) { return h.holds && h.r > 165; }  // its background does not count as the person
    const Hit* hitAt(QPointF pos, double slack) const {
        for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
            if (QLineF(pos, it->c).length() <= it->r + slack) return &*it;
        return nullptr;
    }

    // ---- drawing
    void paint(QPainter& p, const Block& b, double x, double y, double k, double alpha) {
        if (x + b.box.x1 * k < 0 || x + b.box.x0 * k > width() || y + b.box.y1 * k < 0 || y + b.box.y0 * k > height()
            || (b.box.x1 - b.box.x0) * k < 3) return;
        const QRectF near = QRectF(rect()).adjusted(-10, -10, 10, 10);
        p.setOpacity(alpha);
        p.setPen(QPen(T.fg, std::clamp(k * 0.022, 0.6, 5.0)));
        for (const auto& i : b.items)
            if (i.kind == Block::Line) {
                QPointF a(x + i.a.x() * k, y + i.a.y() * k), c(x + i.b.x() * k, y + i.b.y() * k);
                if (clipLine(near, a, c)) p.drawLine(a, c);
            }
        for (const auto& i : b.items) {
            const QPointF c(x + i.x * k, y + i.y * k);
            if (i.kind == Block::Group) paint(p, *i.inner, c.x(), c.y(), k * i.k, alpha);
            else if (i.kind == Block::Mark) drawMark(p, c, i.r * k, alpha);
            else if (i.kind == Block::Disc) drawDisc(p, i, c, k, alpha);
        }
    }
    void drawMark(QPainter& p, QPointF c, double r, double alpha) {  // M, for married
        if (!QRectF(rect()).intersects(QRectF(c.x() - r, c.y() - r, 2 * r, 2 * r))) return;
        p.setOpacity(alpha);
        p.setPen(QPen(T.fg, std::clamp(r * 0.12, 0.6, 3.0)));
        p.setBrush(T.bg);
        circle(p, c, r);
        if (r < 4) return;
        p.setFont(fontOf(std::min(r * 1.15, 400.0), QFont::Normal));
        p.drawText(QRectF(c.x() - 2 * r, c.y() - 2 * r, 4 * r, 4 * r), Qt::AlignCenter, "M");
    }
    // A circle with the current pen and brush. QPainter cannot draw one that is
    // thousands of times the size of the window, so of those only what shows is drawn.
    void circle(QPainter& p, QPointF c, double r) {
        if (r < 4000) return p.drawEllipse(c, r, r);
        const QRectF v = QRectF(rect()).adjusted(-20, -20, 20, 20);
        double far = 0;
        for (QPointF q : {v.topLeft(), v.topRight(), v.bottomLeft(), v.bottomRight()}) far = std::max(far, QLineF(c, q).length());
        if (far < r) return p.fillRect(v, p.brush());
        const QPointF mid = v.center();  // the edge that shows is within `half` of the direction of the window
        const double toward = std::atan2(mid.y() - c.y(), mid.x() - c.x()), half = std::min(PI, 2 * QLineF(v.topLeft(), mid).length() / r);
        QPolygonF edge;
        for (int i = 0; i <= 128; ++i) {
            const double a = toward + half * (i / 64.0 - 1);
            edge << QPointF(c.x() + r * std::cos(a), c.y() + r * std::sin(a));
        }
        QPolygonF body = edge;  // closed on the inner side, beyond the window
        const QPointF in(-std::cos(toward) * 4 * v.width(), -std::sin(toward) * 4 * v.width());
        body << edge.last() + in << edge.first() + in;
        const QPen pen = p.pen();
        p.setPen(Qt::NoPen);
        p.drawPolygon(body);
        p.setPen(pen);
        p.drawPolyline(edge);
    }
    // As the fractal tree colours a clade: the chosen hue with the theme's brightness.
    static QColor tint(const Person* p, double bright = 1) {
        const QColor c = p ? p->color : QColor("#8f96a3");
        return QColor::fromHsvF(std::max(0.0, double(c.hsvHueF())), c.hsvSaturationF(), std::min(1.0, T.val * bright));
    }
    void drawDisc(QPainter& p, const Block::Item& i, QPointF c, double k, double alpha) {
        const double r = i.r * k;
        if (c.x() + r < 0 || c.x() - r > width() || c.y() + r < 0 || c.y() - r > height() || r < 0.4) return;
        const double open = i.inner ? std::clamp((r - 120) / 50, 0.0, 1.0) : 0;
        const bool on = i.p && i.p == sel;
        const QColor full = tint(i.p);
        QColor fill = full;
        if (i.inner) {
            const double t = 0.3 - 0.2 * open;
            auto mix = [t](int a, int b) { return qRound(a + (b - a) * t); };
            fill = QColor(mix(T.bg.red(), full.red()), mix(T.bg.green(), full.green()), mix(T.bg.blue(), full.blue()));
        }
        p.setOpacity(alpha);
        p.setPen(QPen(on ? T.accent : i.inner ? full : tint(i.p, 0.65),
                      on ? std::clamp(r * 0.07, 2.0, 5.0) : std::clamp(r * (i.inner ? 0.035 : 0.06), 0.6, 3.0)));
        p.setBrush(fill);
        circle(p, c, r);
        if (alpha > 0.5) hits_.push_back({c, r, i.p ? i.p : i.of, bool(i.inner)});
        // The family inside: a faint miniature behind the name, then in full.
        if (i.inner && r > 30) paint(p, *i.inner, c.x() + i.ix * k, c.y() + i.iy * k, k * i.k, alpha * std::max(0.1, open));
        if (open < 0.5) {
            p.setOpacity(alpha * (1 - 2 * open));
            const double lum = 0.299 * fill.red() + 0.587 * fill.green() + 0.114 * fill.blue();
            p.setPen(lum > 140 ? QColor("#10131e") : QColor("#f4f6fb"));
            drawLabel(p, i.title, i.p ? i.p->dates : QString(), c, r);
        }
    }
    QFont fontOf(double px, int weight) const {
        QFont f = font();
        f.setPixelSize(std::max(1, int(px)));
        f.setWeight(QFont::Weight(weight));
        return f;
    }
    // The name, with the dates below it, at the largest size that stays inside the disc.
    void drawLabel(QPainter& p, const QString& s, const QString& dates, QPointF c, double r) {
        Label& fit = labels_[s + '\n' + dates];
        if (fit.rows.empty()) {
            const QStringList words = s.split(' ');
            for (int n = 1; n <= std::min(5, int(words.size())); ++n) {
                QStringList lines;
                QString line;
                const double goal = double(s.size()) / n;
                for (const QString& w : words) {
                    if (!line.isEmpty() && lines.size() < n - 1 && line.size() + 1 + w.size() > goal + w.size() / 2.0) { lines << line; line = w; }
                    else line = line.isEmpty() ? w : line + ' ' + w;
                }
                lines << line;
                Label l;
                double tall = 0, reach = 0;
                for (const QString& t : lines) l.rows.push_back({t, QFont::DemiBold, 1, 0});
                if (!dates.isEmpty()) l.rows.push_back({dates, QFont::Normal, 0.78, 0});
                for (const Row& q : l.rows) tall += q.size * 1.2;
                double y = -tall / 2;
                for (Row& q : l.rows) {
                    q.y = y + q.size * 0.6;
                    y += q.size * 1.2;
                    const double w = QFontMetricsF(fontOf(100, q.weight)).horizontalAdvance(q.s) / 100;
                    reach = std::max(reach, std::hypot(w * q.size / 2, std::abs(q.y) + q.size * 0.4));
                }
                l.size = 0.9 / reach;
                if (l.size > fit.size) fit = l;
            }
        }
        const double px = std::min(fit.size * r, 90.0);
        if (px < 5) return;
        for (const Row& q : fit.rows) {
            p.setFont(fontOf(px * q.size, q.weight));
            p.drawText(QRectF(c.x() - r * 2, c.y() + q.y * px - px, r * 4, 2 * px), Qt::AlignCenter | Qt::TextSingleLine, q.s);
        }
    }
};

// A window for one family file. As in the cladogram editor, each change is
// written at once, and the file is reloaded when another program changes it.
class FamilyWindow : public QMainWindow {
    Q_OBJECT
public:
    QString path;

    FamilyWindow(const QString& p, std::unique_ptr<Family> f) : path(p) {
        setAttribute(Qt::WA_DeleteOnClose);
        setAcceptDrops(true);
        resize(1280, 800);
        setWindowTitle("TreeFern — " + path);
        setCentralWidget(canvas);

        auto mk = [this](QMenu* m, const QString& text, QList<QKeySequence> keys, auto fn) {
            QAction* a = m->addAction(text);
            a->setShortcuts(keys);
            connect(a, &QAction::triggered, this, fn);
            return a;
        };
        QMenu* file = menuBar()->addMenu("&File");
        mk(file, "&New family tree…", {QKeySequence::New}, [this] { emit newRequested(); });
        mk(file, "&Open…", {QKeySequence::Open}, [this] { emit openRequested(); });
        mk(file, "Save &As…", {QKeySequence("Ctrl+Shift+S")}, [this] { saveAs(); });
        mk(file, "&Close", {QKeySequence::Close}, [this] { close(); });
        file->addSeparator();
        mk(file, "&Quit", {QKeySequence::Quit}, [] { qApp->closeAllWindows(); });
        QMenu* edit = menuBar()->addMenu("&Edit");
        aUndo = mk(edit, "&Undo", {QKeySequence::Undo}, [this] { step(undone, redone, "Undone"); });
        aRedo = mk(edit, "&Redo", {QKeySequence::Redo, QKeySequence("Ctrl+Shift+Z")}, [this] { step(redone, undone, "Redone"); });
        edit->addSeparator();
        mk(edit, "&Title and notes of the tree…", {}, [this] { editTree(); });
        personMenu = menuBar()->addMenu("&Person");
        aEdit = mk(personMenu, "Edit (E)", {Qt::Key_E, Qt::Key_R}, [this] { editPerson(); });
        personMenu->addSeparator();
        aChild = mk(personMenu, "Add child (A)", {Qt::Key_A, Qt::Key_D}, [this] { addChild(); });
        aSibling = mk(personMenu, "Add sibling (S)", {Qt::Key_S}, [this] { addSibling(); });
        aPartner = mk(personMenu, "Add partner (P)", {Qt::Key_P}, [this] { addPartner(); });
        aParent = mk(personMenu, "Add parent (W)", {Qt::Key_W}, [this] { addParent(); });
        personMenu->addSeparator();
        aFocus = mk(personMenu, "Open the tree on them", {}, [this] {
            FamilyEdit e(fam->json);
            e.top["focus"] = sel()->id;
            commit(e, sel()->id, "The tree now opens on " + sel()->name);
        });
        aUnlink = mk(personMenu, "Remove a link…", {}, [this] { removeLink(); });
        aDelete = mk(personMenu, "Delete (Del)", {Qt::Key_Delete, Qt::Key_Backspace}, [this] { deletePerson(); });
        QMenu* go = menuBar()->addMenu("&Go");
        aBack = mk(go, "&Back", {QKeySequence::Back}, [this] { goBack(); });
        mk(go, "&Start of the tree", {QKeySequence("Alt+Home")}, [this] { remember(); home(); });
        mk(go, "&Redraw from here", {QKeySequence("Ctrl+R")}, [this] { if (sel()) redrawFrom(sel()); });
        mk(go, "&Find a person…", {QKeySequence::Find}, [this] { search->setFocus(); search->selectAll(); });
        QMenu* view = menuBar()->addMenu("&View");
        mk(view, "&Fit the tree", {Qt::Key_Home}, [this] { canvas->fit(); });
        mk(view, "Zoom &in", {QKeySequence("+"), QKeySequence("="), QKeySequence::ZoomIn}, [this] { canvas->zoomBy(1.6); });
        mk(view, "Zoom &out", {QKeySequence("-"), QKeySequence::ZoomOut}, [this] { canvas->zoomBy(1 / 1.6); });
        view->addSeparator();
        aDark = mk(view, "&Dark mode", {QKeySequence("Ctrl+Shift+D")}, [this](bool on) { emit themeRequested(on); });
        aDark->setCheckable(true);

        QFont big = title->font();
        big.setPointSize(16);
        big.setBold(true);
        title->setFont(big);
        search->setPlaceholderText("Search by name…  (Ctrl+F)");
        search->setClearButtonEnabled(true);
        search->installEventFilter(this);
        results->setMaximumHeight(220);
        results->hide();
        for (QLabel* l : {title, dates, kin}) {
            l->setWordWrap(true);
            l->setTextFormat(Qt::PlainText);
        }
        text->setOpenLinks(false);
        auto panel = new QWidget;
        auto v = new QVBoxLayout(panel);
        for (QWidget* w : std::initializer_list<QWidget*>{search, results, title, dates, kin, centreBtn}) v->addWidget(w);
        auto grid = new QGridLayout;
        int cell = 0;
        for (QAction* a : {aChild, aSibling, aPartner, aParent, aEdit, aDelete}) {
            auto b = new QToolButton;
            b->setDefaultAction(a);
            b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            grid->addWidget(b, cell / 2, cell % 2);
            ++cell;
        }
        v->addLayout(grid);
        v->addWidget(text, 1);
        auto dock = new QDockWidget("Person", this);
        dock->setWidget(panel);
        dock->setFeatures(QDockWidget::NoDockWidgetFeatures);
        dock->setMinimumWidth(340);
        addDockWidget(Qt::RightDockWidgetArea, dock);
        status->setText("Click a circle to select that person, double-click to edit. Faded circles hold more family: click or zoom in to open them.");
        statusBar()->addWidget(status);

        connect(canvas, &FamilyCanvas::picked, this, [this](Person* p) { select(p); });
        connect(canvas, &FamilyCanvas::doubleClicked, this, [this] { editPerson(); });
        connect(canvas, &FamilyCanvas::contextMenu, this, [this](Person* p, const QPoint& at) {
            select(p);
            personMenu->exec(at);
        });
        connect(centreBtn, &QPushButton::clicked, this, [this] { if (sel()) redrawFrom(sel()); });
        connect(search, &QLineEdit::textChanged, this, [this] { runSearch(); });
        connect(results, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) { choose(it); });
        connect(text, &QTextBrowser::anchorClicked, this, &FamilyWindow::follow);
        auto changed = [this] { reloadTimer.start(150); };
        reloadTimer.setSingleShot(true);
        connect(&reloadTimer, &QTimer::timeout, this, &FamilyWindow::reload);
        connect(&watcher, &QFileSystemWatcher::fileChanged, this, changed);
        connect(&watcher, &QFileSystemWatcher::directoryChanged, this, changed);
        watch();
        mtime = QFileInfo(path).lastModified();

        fam = std::move(f);
        home();
        restyle();
        canvas->setFocus();  // so that the single-key shortcuts work at once
    }

    void restyle() {
        title->setStyleSheet(colorCss(T.accent));
        dates->setStyleSheet(colorCss(T.dim));
        kin->setStyleSheet(colorCss(T.dim));
        aDark->setChecked(T.dark);
        render();
        canvas->update();
    }

signals:
    void newRequested();
    void openRequested();
    void pathChanged(const QString& path);
    void fileDropped(const QString& path);
    void themeRequested(bool dark);

protected:
    void dragEnterEvent(QDragEnterEvent* e) override {
        if (e->mimeData()->hasUrls() || mimeHasImages(e->mimeData())) e->acceptProposedAction();
    }
    void dropEvent(QDropEvent* e) override {
        if (mimeHasImages(e->mimeData())) {  // pictures go to the selected person
            if (!sel()) return say("Select someone first, then drop the pictures");
            FamilyEdit ed(fam->json);
            QJsonObject o = ed.person(sel()->id);
            QJsonArray pics = o.value("images").toArray();
            for (const QImage& img : imagesFromMime(e->mimeData()))
                if (const QString u = imageToDataUrl(img); !u.isEmpty()) pics.append(u);
            FamilyEdit::put(o, "images", pics);
            ed.setPerson(o);
            commit(ed, sel()->id, "Added pictures to " + sel()->name);
            return;
        }
        const auto urls = e->mimeData()->urls();
        if (!urls.isEmpty() && urls.first().isLocalFile()) emit fileDropped(urls.first().toLocalFile());
    }
    // Up/Down/Enter in the search box drive the result list; Esc clears it.
    bool eventFilter(QObject* o, QEvent* e) override {
        if (o != search || e->type() != QEvent::KeyPress) return QMainWindow::eventFilter(o, e);
        const int key = static_cast<QKeyEvent*>(e)->key(), n = results->count();
        if (key == Qt::Key_Escape) search->clear();
        else if (key == Qt::Key_Down && n) results->setCurrentRow(std::min(n - 1, results->currentRow() + 1));
        else if (key == Qt::Key_Up && n) results->setCurrentRow(std::max(0, results->currentRow() - 1));
        else if (key == Qt::Key_Return || key == Qt::Key_Enter) choose(results->currentItem());
        else return QMainWindow::eventFilter(o, e);
        return true;
    }

private:
    struct Spot { QString sel, centre; bool singled; };  // for Back; ids, as a reload replaces the people

    std::unique_ptr<Family> fam;
    Person* centre = nullptr;   // the chart is drawn from them
    bool singled = false;       // it is their tree, not a family's own overview
    std::vector<Spot> history;
    QFileSystemWatcher watcher;
    QTimer reloadTimer;
    QDateTime mtime;
    FamilyCanvas* canvas = new FamilyCanvas;
    QLineEdit* search = new QLineEdit;
    QListWidget* results = new QListWidget;
    QLabel *title = new QLabel, *dates = new QLabel, *kin = new QLabel;
    QPushButton* centreBtn = new QPushButton("Redraw from here");
    QTextBrowser* text = new QTextBrowser;
    QLabel* status = new QLabel;
    QMenu* personMenu;
    QAction *aBack, *aDark, *aUndo, *aRedo, *aEdit, *aChild, *aSibling, *aPartner, *aParent, *aFocus, *aUnlink, *aDelete;
    std::vector<QJsonObject> undone, redone;  // the file before each change, and after each one undone

    Person* sel() const { return canvas->sel; }

    // ---- moving about
    void remember() {
        history.push_back({sel() ? sel()->id : QString(), centre->id, singled});
        if (history.size() > 200) history.erase(history.begin());
    }
    void showPerson(Person* p) {  // select, without a step in the history
        canvas->sel = p;
        render();
        canvas->update();
    }
    void select(Person* p) {
        if (p == sel()) return;
        remember();
        showPerson(p);
    }
    void go(Person* p) {
        select(p);
        canvas->goTo(p);
    }
    void redraw(Person* p, bool single) {
        centre = p;
        singled = single;
        canvas->setChart(ChartBuilder::build(p));
        canvas->fit();
    }
    void redrawFrom(Person* p) {
        remember();
        redraw(p, true);
        showPerson(p);
    }
    void home() {
        const bool overview = !fam->about.isEmpty();
        redraw(fam->focus, !overview);
        showPerson(overview ? nullptr : fam->focus);
    }
    void restore(const Spot& s) {
        Person *c = fam->find(s.centre), *p = fam->find(s.sel);
        if (!c || (!p && fam->about.isEmpty())) return home();
        if (c != centre || s.singled != singled) redraw(c, s.singled);
        showPerson(p);
        if (p && p != c) canvas->goTo(p);
        else canvas->fit();
    }
    void goBack() {
        if (history.empty()) return;
        const Spot s = history.back();
        history.pop_back();
        restore(s);
    }
    void reload() {
        if (QFile::exists(path) && !watcher.files().contains(path)) watcher.addPath(path);
        const QDateTime m = QFileInfo(path).lastModified();
        if (!m.isValid() || m == mtime) return;
        mtime = m;
        QString err;
        auto next = Family::load(path, err);
        if (!next) return;  // half-written or broken: keep what is shown
        const Spot s{sel() ? sel()->id : QString(), centre->id, singled};
        canvas->setChart(nullptr);
        canvas->sel = centre = nullptr;
        fam = std::move(next);
        undone.clear();
        redone.clear();
        restore(s);
        runSearch();
        say("Reloaded external change " + now());
    }

    // ---- changing the file
    void say(const QString& s) { status->setText(s); }
    void watch() {
        for (const QStringList& old : {watcher.files(), watcher.directories()})
            if (!old.isEmpty()) watcher.removePaths(old);
        watcher.addPaths({path, QFileInfo(path).absolutePath()});
    }
    bool save(const QJsonObject& top) {
        QSaveFile f(path);  // atomic write-and-rename
        const QByteArray bytes = FamilyEdit(top).toJson();
        if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
            QMessageBox::warning(this, "Cannot save", "Cannot write " + path + ".\nThe change was not made.");
            return false;
        }
        mtime = QFileInfo(path).lastModified();
        if (!watcher.files().contains(path)) watcher.addPath(path);  // the rename drops the watch
        return true;
    }
    // Shows `top` in place of the current people, with `id` selected.
    void present(const QJsonObject& top, const QString& id) {
        const QString c = centre->id;
        canvas->setChart(nullptr);
        canvas->sel = centre = nullptr;
        fam = Family::from(top);
        centre = fam->find(c);
        if (!centre) centre = fam->focus;
        canvas->sel = fam->find(id);
        if (!canvas->sel && fam->about.isEmpty()) canvas->sel = centre;
        canvas->setChart(ChartBuilder::build(centre));
        canvas->settle(canvas->sel);
        render();
        runSearch();
    }
    bool changedOutside() {  // do not write over someone else's change
        if (!QFile::exists(path) || QFileInfo(path).lastModified() == mtime) return false;
        reload();
        say("The file was changed by another program and has been reloaded. Please make the change again.");
        return true;
    }
    bool commit(const FamilyEdit& e, const QString& id, const QString& done) {
        if (e.top == fam->json) return true;
        if (changedOutside() || !save(e.top)) return false;
        undone.push_back(fam->json);
        if (undone.size() > 200) undone.erase(undone.begin());
        redone.clear();
        present(e.top, id);
        say(done + "  ·  saved " + now());
        return true;
    }
    void step(std::vector<QJsonObject>& from, std::vector<QJsonObject>& to, const char* done) {
        if (from.empty() || changedOutside() || !save(from.back())) return;
        to.push_back(fam->json);
        const QJsonObject top = from.back();
        from.pop_back();
        present(top, sel() ? sel()->id : QString());
        say(QString("%1  ·  saved %2").arg(done, now()));
    }
    void saveAs() {
        QString p = QFileDialog::getSaveFileName(this, "Save family tree as", path, "TreeFern JSON (*.json);;All files (*)");
        if (p.isEmpty()) return;
        if (QFileInfo(p).suffix().isEmpty()) p += ".json";
        const QString old = std::exchange(path, QFileInfo(p).absoluteFilePath());
        if (!save(fam->json)) { path = old; return; }
        watch();
        setWindowTitle("TreeFern — " + path);
        emit pathChanged(path);
        say("Saved " + now());
    }

    static QString names(const std::vector<Person*>& list, const Person* except = nullptr) {
        QStringList out;
        for (const Person* p : list)
            if (p != except) out << p->name;
        return out.size() > 3 ? QStringList(out.mid(0, 3)).join(", ") + QString(" and %1 more").arg(out.size() - 3) : out.join(", ");
    }
    static QComboBox* kindBox(const QString& kind) {
        auto b = new QComboBox;
        b->addItems({"Married", "Partner", "Divorced"});
        b->setEditable(true);
        b->lineEdit()->setPlaceholderText("Partner");
        b->setCurrentText(kind);
        return b;
    }
    static void acceptKeys(QDialog* dlg, QLineEdit* name, QPushButton* ok) {
        for (auto seq : {QKeySequence("Ctrl+Return"), QKeySequence("Ctrl+Enter")})
            connect(new QShortcut(seq, dlg), &QShortcut::activated, ok, &QPushButton::click);
        connect(name, &QLineEdit::returnPressed, ok, &QPushButton::click);
    }

    // Asks for a new person, or for someone already in the tree. `more` is a row
    // about how they are related. Returns their id once in `e`, or nothing.
    QString askPerson(FamilyEdit& e, const QString& heading, const QString& color, const QString& moreLabel, QWidget* more, QCheckBox* check) {
        QDialog dlg(this);
        dlg.setWindowTitle("Add to the family tree");
        dlg.resize(560, 460);
        auto who = new QComboBox;
        who->addItem("A new person");
        std::vector<Person*> all;
        for (auto& p : fam->people)
            if (!p->group && p.get() != sel()) all.push_back(p.get());
        std::stable_sort(all.begin(), all.end(), [](auto a, auto b) { return a->name.localeAwareCompare(b->name) < 0; });
        for (const Person* p : all) who->addItem(p->name + (p->dates.isEmpty() ? QString() : "  (" + p->dates + ")"), p->id);
        auto name = new QLineEdit, dates = new QLineEdit;
        dates->setPlaceholderText("for example 1809–1882, or b. c. 1850");
        auto info = new QPlainTextEdit;
        info->setPlaceholderText("(no notes)");
        auto pics = new PicStrip(&dlg, {}, {name, dates, info});
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        QPushButton* ok = buttons->addButton("Add", QDialogButtonBox::AcceptRole);
        ok->setDefault(true);
        auto form = new QFormLayout;
        form->addRow("Who", who);
        form->addRow("Name", name);
        form->addRow("Dates", dates);
        form->addRow("Notes", info);
        if (more) form->addRow(moreLabel, more);
        auto v = new QVBoxLayout(&dlg);
        auto head = new QLabel(heading);
        head->setWordWrap(true);
        head->setTextFormat(Qt::PlainText);
        v->addWidget(head);
        v->addLayout(form, 1);
        if (check) v->addWidget(check);
        v->addWidget(pics);
        v->addWidget(buttons);
        auto sync = [&] {
            const bool fresh = who->currentIndex() == 0;
            for (QWidget* w : std::initializer_list<QWidget*>{name, dates, info, pics}) w->setEnabled(fresh);
            ok->setEnabled(!fresh || !name->text().trimmed().isEmpty());
        };
        connect(who, &QComboBox::currentIndexChanged, &dlg, sync);
        connect(name, &QLineEdit::textChanged, &dlg, sync);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        acceptKeys(&dlg, name, ok);
        sync();
        name->setFocus();
        const bool added = runBox(dlg) == QDialog::Accepted;
        // The dialog takes these with it: hand them back to the caller, who reads them.
        for (QWidget* w : std::initializer_list<QWidget*>{more, check})
            if (w) w->setParent(nullptr);
        if (!added) return {};
        e = FamilyEdit(fam->json);  // it may have been reloaded meanwhile
        if (who->currentIndex() > 0) return who->currentData().toString();
        QJsonObject o{{"id", newId()}, {"name", name->text().trimmed()}, {"info", info->toPlainText()}};
        FamilyEdit::put(o, "dates", dates->text().trimmed());
        FamilyEdit::put(o, "color", color);
        FamilyEdit::put(o, "images", QJsonArray::fromStringList(pics->images));
        e.addPerson(o);
        return o.value("id").toString();
    }
    void finish(const FamilyEdit& e, const QString& err, const QString& id) {
        if (!err.isEmpty()) QMessageBox::information(this, "Cannot add this link", err);
        else commit(e, id, "Added " + e.person(id).value("name").toString());
    }
    QString colorOf(const Person* p) const { return FamilyEdit(fam->json).person(p->id).value("color").toString(); }

    void addChild() {
        if (!sel()) return;
        const QString id = sel()->id;
        QComboBox other;
        for (const Union* f : sel()->own)
            if (const Person* m = f->mateOf(sel()); m && !f->step) other.addItem(m->name, m->id);
        other.addItem("Not recorded", QString());
        FamilyEdit e(fam->json);
        const QString c = askPerson(e, "A child of " + sel()->name, colorOf(sel()), "Other parent", &other, nullptr);
        if (c.isEmpty()) return;
        const QString m = other.currentData().toString();
        finish(e, e.addChild(m.isEmpty() ? QStringList{id} : QStringList{id, m}, c), c);
    }
    void addSibling() {
        const Union* f = sel() ? born(sel()) : nullptr;
        if (!f) return;
        QStringList parents;
        for (const Person* p : f->parents) parents << p->id;
        FamilyEdit e(fam->json);
        const QString c = askPerson(e, QString("A brother or sister of %1, child of %2").arg(sel()->name, names(f->parents)), colorOf(sel()), {}, nullptr, nullptr);
        if (!c.isEmpty()) finish(e, e.addChild(parents, c), c);
    }
    void addPartner() {
        if (!sel()) return;
        const QString id = sel()->id;
        std::unique_ptr<QComboBox> kind(kindBox("Married"));
        QCheckBox adopt;
        bool alone = false;
        for (const Union* f : sel()->own)
            if (f->parents.size() == 1 && !f->step) {
                alone = true;
                adopt.setText("Also a parent of " + names(f->kids));
                adopt.setChecked(true);
            }
        FamilyEdit e(fam->json);
        const QString p = askPerson(e, "A husband, wife or partner of " + sel()->name, {}, "Relationship", kind.get(), alone ? &adopt : nullptr);
        if (!p.isEmpty()) finish(e, e.addPartner(id, p, kind->currentText().trimmed(), alone && adopt.isChecked()), p);
    }
    void addParent() {
        if (!sel()) return;
        const QString id = sel()->id;
        const Union* f = born(sel());
        QComboBox as;
        if (!f || f->parents.size() < 2) {
            as.addItem("Parent", 0);
            as.addItem("Probable parent, not recorded", 1);
        }
        as.addItem("Step-parent", 2);
        QCheckBox also;
        const bool others = f && f->parents.size() == 1 && f->kids.size() > 1;
        if (others) {
            also.setText("Also a parent of " + names(f->kids, sel()));
            also.setChecked(true);
        }
        FamilyEdit e(fam->json);
        const QString p = askPerson(e, "A parent of " + sel()->name, colorOf(sel()), "Relationship", &as, others ? &also : nullptr);
        if (p.isEmpty()) return;
        const int how = as.currentData().toInt();
        finish(e, how == 2 ? e.addChild({p}, id, true) : e.addParent(id, p, how == 1, others && also.isChecked()), p);
    }
    static const Union* born(const Person* p) {  // the family they were born in
        for (const Union* f : p->birth)
            if (!f->step) return f;
        return nullptr;
    }

    void editPerson() {
        if (!sel()) return;
        const Person* p = sel();
        const QString id = p->id;
        QJsonObject o = FamilyEdit(fam->json).person(id);
        QDialog dlg(this);
        dlg.setWindowTitle("Edit person");
        dlg.resize(600, 640);
        auto name = new QLineEdit(o.value("name").toString()), dates = new QLineEdit(o.value("dates").toString());
        dates->setPlaceholderText("for example 1809–1882, or b. c. 1850");
        auto info = new QPlainTextEdit(o.value("info").toString());
        info->setPlaceholderText("(no notes)");
        QColor color = p->color;
        auto colorBtn = new QPushButton("Change…");
        auto swatch = [&] {
            QPixmap px(16, 16);
            px.fill(color);
            colorBtn->setIcon(QIcon(px));
        };
        swatch();
        connect(colorBtn, &QPushButton::clicked, &dlg, [&] {
            QColorDialog cd(color, &dlg);
            cd.setWindowTitle("Colour");
            if (runBox(cd) == QDialog::Accepted && cd.selectedColor().isValid()) { color = cd.selectedColor(); swatch(); }
        });
        auto form = new QFormLayout;
        form->addRow("Name", name);
        form->addRow("Dates", dates);
        form->addRow("Colour", colorBtn);
        form->addRow("Notes", info);

        std::vector<std::pair<QString, QComboBox*>> kinds;     // by partner
        std::vector<std::pair<QString, QCheckBox*>> probable;  // by parent
        for (const Union* f : p->own)
            if (const Person* m = f->mateOf(p); m && !f->step) {
                kinds.push_back({m->id, kindBox(f->kind)});
                form->addRow("With " + m->name, kinds.back().second);
            }
        if (const Union* f = born(p))
            for (const Person* x : f->parents) {
                auto c = new QCheckBox("Probable, not recorded");
                c->setChecked(f->isLikely(x, p));
                probable.push_back({x->id, c});
                form->addRow("Child of " + x->name, c);
            }

        static const char* const FIELDS[] = {"title", "url", "note"};
        const QJsonArray sources = o.value("sources").toArray();
        auto table = new QTableWidget(int(sources.size()) + 1, 3);
        table->setHorizontalHeaderLabels({"Source", "Web address", "Note"});
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->verticalHeader()->hide();
        table->setMinimumHeight(110);
        for (int i = 0; i < sources.size(); ++i) {
            for (int c = 0; c < 3; ++c) table->setItem(i, c, new QTableWidgetItem(sources[i].toObject().value(FIELDS[c]).toString()));
            table->item(i, 0)->setData(Qt::UserRole, i);
        }
        auto cell = [table](int r, int c) { const auto it = table->item(r, c); return it ? it->text().trimmed() : QString(); };
        auto blank = [cell](int r) { return (cell(r, 0) + cell(r, 1) + cell(r, 2)).isEmpty(); };
        auto original = [=](int r) {  // the source a row started as
            const QVariant i = table->item(r, 0) ? table->item(r, 0)->data(Qt::UserRole) : QVariant();
            return i.isValid() ? sources[i.toInt()].toObject() : QJsonObject();
        };
        connect(table, &QTableWidget::cellChanged, &dlg, [=](int r, int) {  // always one empty row to type in
            if (r == table->rowCount() - 1 && !blank(r)) table->insertRow(r + 1);
        });
        form->addRow("Sources", table);

        auto pics = new PicStrip(&dlg, p->images, {name, dates, info});
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        QPushButton* ok = buttons->button(QDialogButtonBox::Ok);
        auto inner = new QWidget;
        inner->setLayout(form);
        auto scroll = new QScrollArea;
        scroll->setWidget(inner);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto v = new QVBoxLayout(&dlg);
        v->addWidget(scroll, 1);
        v->addWidget(pics);
        v->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
            table->setCurrentItem(nullptr);  // take what is still being typed
            for (int r = 0; r < table->rowCount(); ++r)
                if (const QString u = cell(r, 1); !blank(r) && !u.startsWith("http://") && !u.startsWith("https://")
                    && (original(r).isEmpty() || original(r).value("url").toString().trimmed() != u)) {
                    QMessageBox::information(&dlg, "Sources", "Each source needs a web address that starts with http:// or https://.");
                    return;
                }
            dlg.accept();
        });
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        connect(name, &QLineEdit::textChanged, &dlg, [ok](const QString& t) { ok->setEnabled(!t.trimmed().isEmpty()); });
        acceptKeys(&dlg, name, ok);
        name->selectAll();
        name->setFocus();
        const QStringList picsWere = p->images;
        const QString nameWas = name->text(), datesWere = dates->text(), infoWas = info->toPlainText();
        const QColor colorWas = color;
        if (runBox(dlg) != QDialog::Accepted) return;

        FamilyEdit e(fam->json);  // it may have been reloaded meanwhile
        o = e.person(id);
        if (o.isEmpty() || !fam->find(id)) return;
        if (name->text() != nameWas) o["name"] = name->text().trimmed();
        if (info->toPlainText() != infoWas) o["info"] = info->toPlainText();
        if (dates->text() != datesWere) FamilyEdit::put(o, "dates", dates->text().trimmed());
        if (color != colorWas) o["color"] = color.name();
        if (pics->images != picsWere) FamilyEdit::put(o, "images", QJsonArray::fromStringList(pics->images));
        QJsonArray list;
        for (int r = 0; r < table->rowCount(); ++r) {
            if (blank(r)) continue;
            QJsonObject src = original(r);  // keeps anything else recorded about it
            for (int c = 0; c < 3; ++c)
                if (cell(r, c) != src.value(FIELDS[c]).toString().trimmed()) FamilyEdit::put(src, FIELDS[c], cell(r, c));
            if (const int i = src.value("image").toInt(-1); i >= 0 && i < picsWere.size() && pics->images != picsWere) {
                const int at = int(pics->images.indexOf(picsWere[i]));  // it may have moved, or gone
                if (at < 0) src.remove("image");
                else src["image"] = at;
            }
            list.append(src);
        }
        if (list != sources) FamilyEdit::put(o, "sources", list);
        e.setPerson(o);
        for (const auto& [mate, box] : kinds)
            for (const Union* f : fam->find(id)->own)
                if (const Person* m = f->mateOf(fam->find(id)); m && m->id == mate && !f->step && f->kind != box->currentText().trimmed())
                    e.setKind(f->index, box->currentText().trimmed());
        if (const Union* f = born(fam->find(id)))
            for (const auto& [parent, box] : probable)
                if (const Person* x = fam->find(parent); x && f->isLikely(x, fam->find(id)) != box->isChecked()) e.setLikely(parent, id, box->isChecked());
        commit(e, id, "Edited " + name->text().trimmed());
    }

    void editTree() {
        QDialog dlg(this);
        dlg.setWindowTitle("Title and notes of the tree");
        dlg.resize(560, 360);
        auto name = new QLineEdit(fam->title);
        auto info = new QPlainTextEdit(fam->about);
        info->setPlaceholderText("(none: the tree opens on a person)");
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        auto form = new QFormLayout(&dlg);
        form->addRow("Title", name);
        form->addRow("Notes", info);
        form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        acceptKeys(&dlg, name, buttons->button(QDialogButtonBox::Ok));
        if (runBox(dlg) != QDialog::Accepted) return;
        FamilyEdit e(fam->json);
        FamilyEdit::put(e.top, "title", name->text().trimmed());
        FamilyEdit::put(e.top, "about", info->toPlainText().trimmed());
        commit(e, sel() ? sel()->id : QString(), "Edited the title and notes");
    }

    // Asks first if the change would cut people off from the rest of the tree.
    bool confirmSplit(const FamilyEdit& e, const QString& nextTo, int removed, const QString& what) {
        const QJsonObject was = fam->json;
        const auto next = Family::from(e.top);
        const Person* p = next ? next->find(nextTo) : nullptr;
        if (!p) return true;
        const int lost = fam->connected(fam->find(nextTo)) - removed - next->connected(p);
        if (lost < 1) return true;
        QMessageBox box(QMessageBox::Warning, what, QString("This separates %1 from the rest of the tree.").arg(lost == 1 ? QString("1 person") : QString("%1 people").arg(lost)),
                        QMessageBox::Cancel, this);
        box.setInformativeText("They stay in the file, and can be found by name and linked again. You can undo this with Ctrl+Z.");
        QPushButton* go = box.addButton(what, QMessageBox::DestructiveRole);
        box.setDefaultButton(QMessageBox::Cancel);
        runBox(box);
        return box.clickedButton() == go && fam->json == was;  // not reloaded meanwhile
    }

    void removeLink() {
        if (!sel()) return;
        const Person* p = sel();
        const QString id = p->id;
        struct Link { QString text; int family; QString parent, child, other; };  // no child: the couple
        std::vector<Link> links;
        for (const Union* f : p->birth)
            for (const Person* x : f->parents) links.push_back({(f->step ? "Stepchild of " : "Child of ") + x->name, f->index, x->id, id, x->id});
        for (const Union* f : p->own) {
            if (const Person* m = f->mateOf(p); m && f->kids.empty()) links.push_back({"Partner of " + m->name, f->index, {}, {}, m->id});
            for (const Person* c : f->kids) links.push_back({(f->step ? "Step-parent of " : "Parent of ") + c->name, f->index, id, c->id, c->id});
        }
        if (links.empty()) return say(p->name + " is not linked to anyone");
        QInputDialog in(this);
        QStringList items;
        for (size_t i = 0; i < links.size(); ++i) items << links[i].text;
        in.setWindowTitle("Remove a link");
        in.setLabelText(p->name + " will no longer be:");
        in.setComboBoxItems(items);
        const QJsonObject was = fam->json;
        if (runBox(in) != QDialog::Accepted) return;
        if (fam->json != was) return say("The file changed meanwhile. Please try again.");
        const Link l = links[std::max(0, int(items.indexOf(in.textValue())))];
        FamilyEdit e(fam->json);
        if (l.child.isEmpty()) e.removeFamily(l.family);
        else e.unlinkParent(l.family, l.parent, l.child);
        if (confirmSplit(e, id, 0, "Remove the link")) commit(e, id, "Removed the link");
    }

    void deletePerson() {
        if (!sel()) return;
        const Person* p = sel();
        if (fam->people.size() < 2) return say("A tree needs at least one person");
        // Whoever is selected next: a parent, partner or child, else where the chart is drawn from.
        QString nextTo;
        for (const Union* f : p->birth) if (nextTo.isEmpty()) nextTo = f->parents[0]->id;
        for (const Union* f : p->own) if (const Person* m = f->mateOf(p); m && nextTo.isEmpty()) nextTo = m->id;
        for (const Union* f : p->own) if (nextTo.isEmpty() && !f->kids.empty()) nextTo = f->kids[0]->id;
        const bool linked = !nextTo.isEmpty();
        if (!linked) nextTo = p != centre ? centre->id : fam->people[fam->people[0].get() == p]->id;
        FamilyEdit e(fam->json);
        e.removePerson(p->id);
        if (e.top.value("focus").toString() == p->id) e.top["focus"] = nextTo;
        const QString name = p->name;
        if (!linked || confirmSplit(e, nextTo, 1, "Delete")) commit(e, nextTo, "Deleted " + name);
    }

    // ---- panel. Links are person:<index>, picture:<index> or a web address.
    void follow(const QUrl& url) {
        const int i = url.path().toInt();
        if (url.scheme() == "person") {
            if (i < int(fam->people.size())) go(fam->people[i].get());
        } else if (url.scheme() == "picture") {
            const QString id = sel() ? sel()->id : QString();
            showPictures(this, [this, id] { const Person* p = fam->find(id); return p ? p->images : QStringList(); }, i);
        } else if (url.scheme() == "http" || url.scheme() == "https") QDesktopServices::openUrl(url);
    }
    QString link(const Person* p) const {
        const auto it = std::find_if(fam->people.begin(), fam->people.end(), [p](auto& x) { return x.get() == p; });
        return QString("<a href=\"person:%1\" style=\"color:%2; text-decoration:none\">%3</a>")
            .arg(it - fam->people.begin()).arg(T.link.name(), p->name.toHtmlEscaped());
    }
    void render() {
        Person* p = sel();
        aBack->setEnabled(!history.empty());
        aUndo->setEnabled(!undone.empty());
        aRedo->setEnabled(!redone.empty());
        for (QAction* a : {aEdit, aChild, aPartner, aParent, aFocus, aUnlink, aDelete}) a->setEnabled(p);
        aSibling->setEnabled(p && born(p));
        aSibling->setToolTip(p && !born(p) ? "Add a parent first" : "Add sibling (S)");
        title->setText(p ? p->name : fam->title);
        dates->setText(p ? p->dates : QString());
        dates->setVisible(!dates->text().isEmpty());
        const QString k = p && singled ? fam->kinship(centre, p) : QString();
        kin->setText(k.isEmpty() ? QString() : QString("%1’s %2").arg(centre->name, k));
        kin->setVisible(!k.isEmpty());
        centreBtn->setVisible(p && !(singled && p == centre));

        const auto small = [](const QString& s) { return QString("<p style=\"%1; margin-bottom:2px\">%2</p>").arg(colorCss(T.dim), s); };
        QString html;
        text->clear();
        const QString info = p ? p->info : fam->about;
        if (!info.isEmpty()) html += linkified(info, T.link);
        if (p) {
            const auto picture = [&](int i) {
                QImage img = i < 0 || i >= p->images.size() ? QImage() : imageFromDataUrl(p->images[i]);
                if (img.isNull()) return QString();
                if (img.width() > 280 || img.height() > 280) img = img.scaled(280, 280, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                const QString name = QString("picture:%1").arg(i);
                text->document()->addResource(QTextDocument::ImageResource, QUrl(name), img);
                return QString("<p><a href=\"%1\"><img src=\"%1\"></a></p>").arg(name);
            };
            for (int i = 0; i < p->images.size(); ++i)  // those of a source are shown with it
                if (std::none_of(p->sources.begin(), p->sources.end(), [i](auto& s) { return s.image == i; })) html += picture(i);
            for (const auto& [heading, list] : fam->relatives(p)) {
                QStringList names;
                for (const auto& r : list) names << link(r.who) + (r.likely ? " (likely)" : "");
                html += small(heading) + "<div>" + names.join("<br>") + "</div>";
            }
            const auto steps = singled && p != centre ? fam->path(p, centre) : std::vector<Family::Step>();
            if (steps.size() > 2) {
                html += small("Path to " + centre->name.toHtmlEscaped()) + "<div>";
                for (const auto& s : steps) html += link(s.who) + (s.is.isEmpty() ? QString() : ", " + s.is + " of<br>");
                html += "</div>";
            }
            if (!p->sources.empty()) {
                html += small("Sources");
                for (const auto& s : p->sources) {
                    html += QString("<div><a href=\"%1\" style=\"color:%2\">%3</a></div>").arg(s.url.toHtmlEscaped(), T.link.name(), s.name.toHtmlEscaped());
                    if (!s.note.isEmpty()) html += "<div style=\"margin-bottom:6px\">" + s.note.toHtmlEscaped().replace('\n', "<br>") + "</div>";
                    html += picture(s.image);
                }
            }
        }
        text->setHtml(html);
    }

    // ---- search
    void runSearch() {
        results->clear();
        const QString q = search->text().trimmed();
        results->setVisible(!q.isEmpty());
        if (q.isEmpty()) return;
        const auto hits = fam->search(q);
        if (hits.empty()) (new QListWidgetItem("(no matches)", results))->setFlags(Qt::NoItemFlags);
        for (size_t i = 0; i < std::min(hits.size(), size_t(MAX_SEARCH)); ++i) {
            QStringList up;
            for (const Union* f : hits[i]->birth)
                for (const Person* x : f->parents) up << x->name;
            const bool group = !hits[i]->birth.empty() && hits[i]->birth[0]->parents[0]->group;
            auto it = new QListWidgetItem(hits[i]->name + (up.isEmpty() ? QString() : group ? "   · one of " + up[0] : "   · child of " + up.join(" and ")), results);
            it->setData(Qt::UserRole, hits[i]->id);
        }
        if (!hits.empty()) results->setCurrentRow(0);
    }
    void choose(QListWidgetItem* it) {
        Person* p = it ? fam->find(it->data(Qt::UserRole).toString()) : nullptr;
        if (!p) return;
        search->clear();
        canvas->setFocus();
        go(p);
    }
};

// -------------------------------------------------------- main window ---
static const char* FILE_FILTER = "TreeFern JSON (*.json);;All files (*)";

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow() {
        resize(1280, 800);
        setAcceptDrops(true);
        setCentralWidget(canvas);

        auto mk = [this](const QString& text, QList<QKeySequence> keys, auto fn) {
            auto a = new QAction(text, this);
            a->setShortcuts(keys);
            a->setShortcutContext(Qt::WindowShortcut);
            connect(a, &QAction::triggered, this, fn);
            addAction(a);  // shortcuts work even for actions not in any menu
            return a;
        };

        QMenu* fileMenu = menuBar()->addMenu("&File");
        fileMenu->addAction(mk("&New cladogram…", {QKeySequence::New}, [this] { fileNew(); }));
        fileMenu->addAction(mk("New &family tree…", {QKeySequence("Ctrl+Shift+N")}, [this] { fileNewFamily(); }));
        fileMenu->addAction(mk("&Open…", {QKeySequence::Open}, [this] { fileOpen(); }));
        recentMenu = fileMenu->addMenu("Open &Recent");
        connect(recentMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildRecentMenu);
        fileMenu->addAction(aSaveAs = mk("Save &As…", {QKeySequence("Ctrl+Shift+S")}, [this] { fileSaveAs(); }));
        fileMenu->addAction(aExport = mk("&Export image…", {QKeySequence("Ctrl+E")}, [this] { fileExport(); }));
        fileMenu->addSeparator();
        fileMenu->addAction(mk("&Quit", {QKeySequence::Quit}, [] { qApp->closeAllWindows(); }));

        aAdd      = mk("Add child (A)", {Qt::Key_A, Qt::Key_D}, [this] { actAdd(); });
        aSister   = mk("Add sister (S)", {Qt::Key_S}, [this] { actAdd(true); });
        aEdit     = mk("Edit (E)", {Qt::Key_E, Qt::Key_R}, [this] { actEdit(); });
        aCollapse = mk("Collapse (C)", {Qt::Key_C}, [this] { actCollapse(); });
        aColor    = mk("Colour… (K)", {Qt::Key_K}, [this] { actColor(); });
        aFocus    = mk("Focus (F)", {Qt::Key_F}, [this] { if (auto n = sel()) canvas->focusOn(n); });
        aDelete   = mk("Delete (Del)", {Qt::Key_Delete, Qt::Key_Backspace}, [this] { actDelete(); });
        aCut      = mk("Cut subtree (X)", {Qt::Key_X, QKeySequence::Cut}, [this] { actCut(); });
        aPaste    = mk("Paste here (V)", {Qt::Key_V, QKeySequence::Paste}, [this] { actPaste(); });
        QAction* aFind = mk("Find clade…", {QKeySequence::Find}, [this] { panel->focusSearch(); });
        mk("Escape", {Qt::Key_Escape}, [this] {
            if (!canvas->cutId.isEmpty()) { canvas->cutId.clear(); model.status = "Cut cancelled"; }
            else canvas->selId.clear();
            refresh();
        });
        // Spread / shrink / curl only affect the standard layout, so only it is recomputed.
        auto layoutKey = [this, &mk](QList<QKeySequence> keys, auto fn) {
            mk("", keys, [this, fn] {
                fn(canvas->lay);
                if (canvas->lay.style == Layout::Standard) canvas->relayout();
                updateHud();
            });
        };
        layoutKey({Qt::Key_Plus, Qt::Key_Equal}, [](Layout& l) { l.spread = std::min(340 * DEG, l.spread + 10 * DEG); });
        layoutKey({Qt::Key_Minus}, [](Layout& l) { l.spread = std::max(20 * DEG, l.spread - 10 * DEG); });
        layoutKey({Qt::Key_BracketLeft}, [](Layout& l) { l.shrink = std::max(0.4, l.shrink - 0.02); });
        layoutKey({Qt::Key_BracketRight}, [](Layout& l) { l.shrink = std::min(0.9, l.shrink + 0.02); });
        // curl: ',' = less (toward -1, counter-clockwise), '.' = more (toward +1, clockwise)
        layoutKey({Qt::Key_Comma}, [](Layout& l) { l.curl = std::max(-1.0, l.curl - 0.05); });
        layoutKey({Qt::Key_Period}, [](Layout& l) { l.curl = std::min(1.0, l.curl + 0.05); });

        QMenu* editMenu = menuBar()->addMenu("&Edit");
        editMenu->addAction(mk("&Undo", {QKeySequence::Undo}, [this] { undoRedo(model.undo()); }));
        editMenu->addAction(mk("&Redo", {QKeySequence::Redo, QKeySequence("Ctrl+Shift+Z")}, [this] { undoRedo(model.redo()); }));
        editMenu->addSeparator();
        editMenu->addAction(aPalette = mk("Command &palette…", {QKeySequence("Ctrl+K")}, [this] { openPalette(); }));

        QMenu* cladeMenu = menuBar()->addMenu("&Clade");
        fillCladeMenu(cladeMenu, aFind);
        cladeMenu->addSeparator();
        QMenu* goMenu = cladeMenu->addMenu("&Go to");
        struct NavKey { const char* text; Qt::Key key; Nav dir; };
        for (const NavKey& k : {NavKey{"Heaviest daughter", Qt::Key_Up, Nav::Daughter},
                                NavKey{"Sister to the right", Qt::Key_Right, Nav::Right},
                                NavKey{"Sister to the left", Qt::Key_Left, Nav::Left},
                                NavKey{"Mother", Qt::Key_Down, Nav::Mother}})
            goMenu->addAction(mk(k.text, {k.key}, [this, d = k.dir] { navigate(d); }));

        QMenu* viewMenu = menuBar()->addMenu("&View");
        auto radio = [viewMenu](QActionGroup* g, QAction* a) {
            a->setCheckable(true);
            g->addAction(a);
            viewMenu->addAction(a);
            return a;
        };
        viewMenu->addSection("Style");
        auto styleGroup = new QActionGroup(this);
        for (Layout::Style st : {Layout::Standard, Layout::Disks, Layout::Rectangular, Layout::Circular})
            styleActs.push_back(radio(styleGroup, mk(Layout::styleName(st), {QKeySequence(QString("Ctrl+%1").arg(st + 1))},
                                                     [this, st] { setStyle(st); })));
        viewMenu->addSection("Theme");
        viewMenu->addAction(aDark = mk("Dark mode", {QKeySequence("Ctrl+Shift+D")}, [this](bool on) { applyTheme(on); }));
        aDark->setCheckable(true);
        viewMenu->addSeparator();
        viewMenu->addAction(mk("Fit view", {Qt::Key_Home}, [this] { canvas->fitView(); }));

        panel = new InfoPanel(&model, {aAdd, aSister, aEdit, aCollapse, aColor, aFocus, aCut, aPaste, aDelete});
        auto dock = new QDockWidget("Clade", this);
        dock->setWidget(panel);
        dock->setFeatures(QDockWidget::NoDockWidgetFeatures);
        dock->setMinimumWidth(340);
        addDockWidget(Qt::RightDockWidgetArea, dock);
        statusBar()->addWidget(hud, 1);

        connect(&model, &Model::treeChanged, this, [this] { canvas->relayout(); panel->runSearch(); refresh(); });
        connect(&model, &Model::statusChanged, this, &MainWindow::updateHud);
        connect(canvas, &Canvas::viewChanged, this, &MainWindow::updateHud);
        connect(canvas, &Canvas::clicked, this, &MainWindow::select);
        connect(panel, &InfoPanel::selectRequested, this, &MainWindow::select);
        connect(panel, &InfoPanel::searchChosen, this, &MainWindow::jumpTo);
        connect(panel, &InfoPanel::picturesDropped, this, [this](const QList<QImage>& imgs) { addPictures(canvas->selId, imgs); });
        connect(panel, &InfoPanel::pictureOpened, this, [this](int i) {
            const QString id = canvas->selId;
            showPictures(this, [this, id] { const Node* n = model.find(id); return n ? n->images : QStringList(); }, i);
        });
        connect(panel, &InfoPanel::pictureRemoved, this, [this](int i) {
            Node* n = sel();
            if (!n || i >= n->images.size()) return;
            n->images.removeAt(i);
            model.commit();
            model.status = QString("Removed a picture from '%1'").arg(n->name);
            updateHud();
        });
        connect(canvas, &Canvas::doubleClicked, this, [this](const QString& id) { select(id); actEdit(); });
        connect(canvas, &Canvas::contextMenu, this, [this](const QString& id, const QPoint& g) {
            if (!id.isEmpty()) select(id);
            if (!sel()) return;
            QMenu m;
            fillCladeMenu(&m);
            m.exec(g);
        });

        QSettings s;  // restore view preferences
        const int st = std::clamp(s.value("view/style", int(Layout::Standard)).toInt(), 0, int(Layout::Circular));
        canvas->lay.style = Layout::Style(st);
        styleActs[st]->setChecked(true);
        applyTheme(s.value("view/dark", true).toBool());
        canvas->relayout(false);
        refresh();
    }

    // A cladogram opens in this window, a family file in a window of its own.
    bool openPath(const QString& p) {
        QString err = model.open(p);
        if (!err.isEmpty()) {
            QString famErr;
            if (auto fam = Family::load(p, famErr)) {
                openFamily(QFileInfo(p).absoluteFilePath(), std::move(fam));
                return true;
            }
            if (!famErr.isEmpty()) err = famErr;
        }
        const bool ok = switched(err, "Cannot open file");
        if (ok && !isVisible()) show();  // hidden while only family files were open
        return ok;
    }

    // Open p if it exists, otherwise create it containing the sample tree.
    bool openOrCreate(const QString& p) {
        return QFile::exists(p) ? openPath(p) : switched(model.create(p, sampleTree()), "Cannot create file");
    }

    // Returns whether a file is open afterwards.
    bool startupPrompt() {
        QMessageBox box(this);
        box.setWindowTitle("TreeFern");
        box.setText("Open an existing cladogram or family tree, or create a new one?");
        auto bOpen = box.addButton("Open…", QMessageBox::AcceptRole);
        auto bNew = box.addButton("New cladogram…", QMessageBox::AcceptRole);
        auto bFamily = box.addButton("New family tree…", QMessageBox::AcceptRole);
        auto bSample = box.addButton("New from sample…", QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Cancel);
        runBox(box);
        if (box.clickedButton() == bOpen) fileOpen();
        else if (box.clickedButton() == bNew) fileNew();
        else if (box.clickedButton() == bFamily) fileNewFamily();
        else if (box.clickedButton() == bSample) fileNew(true);
        return model.isOpen() || !familyWindows().isEmpty();
    }

protected:
    void dragEnterEvent(QDragEnterEvent* e) override {
        if (e->mimeData()->hasUrls() || mimeHasImages(e->mimeData())) e->acceptProposedAction();
    }
    // Pictures dragged over the tree highlight the clade they would be added to.
    void dragMoveEvent(QDragMoveEvent* e) override {
        e->acceptProposedAction();
        const Node* n = mimeHasImages(e->mimeData()) ? pictureTarget(e->position()) : nullptr;
        canvas->setDragHover(n ? n->id : QString());
    }
    void dragLeaveEvent(QDragLeaveEvent*) override { canvas->setDragHover({}); }
    void dropEvent(QDropEvent* e) override {
        canvas->setDragHover({});
        if (mimeHasImages(e->mimeData())) {
            if (const Node* n = pictureTarget(e->position())) addPictures(n->id, imagesFromMime(e->mimeData()));
            else {
                model.status = "Drop pictures onto a clade to add them to its notes";
                updateHud();
            }
            return;
        }
        const auto urls = e->mimeData()->urls();
        if (!urls.isEmpty() && urls.first().isLocalFile()) openPath(urls.first().toLocalFile());
    }

private:
    enum class Nav { Daughter, Right, Left, Mother };

    Model model;
    Canvas* canvas = new Canvas(&model);
    InfoPanel* panel = nullptr;
    QLabel* hud = new QLabel;
    QMenu* recentMenu = nullptr;
    QAction *aAdd, *aSister, *aEdit, *aCollapse, *aColor, *aFocus, *aDelete, *aCut, *aPaste, *aSaveAs, *aExport;
    QAction *aDark, *aPalette = nullptr;
    std::vector<QAction*> styleActs;  // indexed by Layout::Style

    Node* sel() const { return model.find(canvas->selId); }

    // The clade a picture dropped at window position p goes to: the one under
    // it in the tree, else the selection.
    const Node* pictureTarget(QPointF p) const {
        const QPointF q = canvas->mapFrom(this, p.toPoint());
        if (canvas->rect().contains(q.toPoint()))
            if (const Node* n = canvas->nodeAt(q)) return n;
        return sel();
    }

    void addPictures(const QString& id, const QList<QImage>& imgs) {
        Node* n = model.find(id);
        if (!n) return;
        QStringList urls;
        for (const QImage& img : imgs)
            if (const QString u = imageToDataUrl(img); !u.isEmpty()) urls << u;
        if (urls.isEmpty()) return;
        n->images += urls;
        model.commit();
        model.status = QString("Added %1 to '%2'").arg(urls.size() == 1 ? QString("a picture") : QString("%1 pictures").arg(urls.size()), n->name);
        updateHud();
    }
    void select(const QString& id) { canvas->selId = id; refresh(); }

    void fillCladeMenu(QMenu* m, QAction* extra = nullptr) {
        m->addActions({aAdd, aSister, aEdit, aCollapse, aColor, aFocus});
        if (extra) m->addAction(extra);
        m->addSeparator();
        m->addActions({aCut, aPaste});
        m->addSeparator();
        m->addAction(aDelete);
    }

    // Expand collapsed ancestors so the node is laid out, then select it and fly there.
    void jumpTo(const QString& id) {
        Node* n = model.find(id);
        if (!n) return;
        bool expanded = false;
        for (Node* a = n->parent; a; a = a->parent)
            if (a->collapsed) { a->collapsed = false; expanded = true; }
        canvas->selId = id;
        if (expanded) model.commit();
        if ((n = model.find(id))) canvas->focusOn(n);
        refresh();
        canvas->setFocus();
    }

    // ---- view settings
    void setStyle(Layout::Style st) {
        canvas->lay.style = st;
        styleActs[st]->setChecked(true);
        canvas->relayout(false);  // frames mean different things per style: don't morph
        canvas->fitView();
        QSettings().setValue("view/style", int(st));
        updateHud();
    }

    void applyTheme(bool dark) {
        T = makeTheme(dark);
        applyPalette(T);
        panel->restyle();
        aDark->setChecked(dark);
        QSettings().setValue("view/dark", dark);
        canvas->update();
        for (FamilyWindow* w : familyWindows()) w->restyle();
    }

    // ---- navigation, in on-screen order (Layout::ordered)
    void goTo(const Node* n) {
        canvas->selId = n->id;
        canvas->ensureVisible(n);
        refresh();
    }

    void navigate(Nav d) {
        Node* n = sel();
        if (!n) {
            if (Node* r = model.root()) goTo(r);
            return;
        }
        const Node* target = nullptr;
        if (d == Nav::Mother) {
            if (!(target = n->parent)) model.status = "Already at the root clade";
        } else if (d == Nav::Daughter) {
            if (n->kids.empty()) model.status = QString("'%1' has no daughters").arg(n->name);
            else if (n->collapsed) model.status = QString("'%1' is collapsed — press C to expand").arg(n->name);
            else target = canvas->lay.ordered(n).back();
        } else if (!n->parent) {
            model.status = "The root clade has no sisters";
        } else if (const auto sis = canvas->lay.ordered(n->parent); sis.size() < 2) {
            model.status = QString("'%1' has no sisters").arg(n->name);
        } else {  // wraps around at either end
            const int count = int(sis.size()), i = int(std::find(sis.begin(), sis.end(), n) - sis.begin());
            target = sis[(i + (d == Nav::Right ? 1 : -1) + count) % count];
        }
        if (target) goTo(target);
        else refresh();
    }

    // ---- genealogy windows
    static QList<FamilyWindow*> familyWindows() {
        QList<FamilyWindow*> out;
        for (QWidget* w : QApplication::topLevelWidgets())
            if (auto f = qobject_cast<FamilyWindow*>(w); f && f->isVisible()) out << f;
        return out;
    }
    void openFamily(const QString& p, std::unique_ptr<Family> fam) {
        FamilyWindow* w = nullptr;
        for (FamilyWindow* f : familyWindows())
            if (f->path == p) w = f;
        if (!w) {
            w = new FamilyWindow(p, std::move(fam));
            connect(w, &FamilyWindow::openRequested, this, [this, w] { fileOpen(w); });
            connect(w, &FamilyWindow::newRequested, this, [this, w] { fileNewFamily(w); });
            connect(w, &FamilyWindow::pathChanged, this, &MainWindow::addRecent);
            connect(w, &FamilyWindow::fileDropped, this, &MainWindow::openPath);
            connect(w, &FamilyWindow::themeRequested, this, &MainWindow::applyTheme);
            w->show();
        }
        w->raise();
        w->activateWindow();
        addRecent(p);
        if (!model.isOpen()) hide();  // nothing in it
    }

    // ---- file handling
    // Show `err` if there is one; otherwise finish switching to the model's new file.
    bool switched(const QString& err, const char* title, bool resetView = true) {
        if (!err.isEmpty()) {
            QMessageBox::warning(this, title, err);
            return false;
        }
        if (resetView) {
            canvas->selId.clear();
            canvas->cutId.clear();
        }
        setWindowTitle("TreeFern — " + model.path);
        addRecent(model.path);
        canvas->relayout(!resetView);
        if (resetView) canvas->fitView();
        panel->runSearch();
        refresh();
        return true;
    }

    QString startDir() const {
        return model.path.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
                                    : QFileInfo(model.path).absolutePath();
    }

    QString askSavePath(const char* title, const QString& start) {
        QString p = QFileDialog::getSaveFileName(this, title, start, FILE_FILTER);
        if (!p.isEmpty() && QFileInfo(p).suffix().isEmpty()) p += ".json";
        return p;
    }

    void fileOpen(FamilyWindow* from = nullptr) {
        const QString p = QFileDialog::getOpenFileName(from ? static_cast<QWidget*>(from) : this, "Open cladogram or family tree",
                                                       from ? QFileInfo(from->path).absolutePath() : startDir(), FILE_FILTER);
        if (!p.isEmpty()) openPath(p);
    }

    void fileNewFamily(FamilyWindow* from = nullptr) {
        QWidget* over = from ? static_cast<QWidget*>(from) : this;
        QDialog dlg(over);
        dlg.setWindowTitle("New family tree");
        auto title = new QLineEdit, name = new QLineEdit;
        title->setPlaceholderText("for example The Darwin family (optional)");
        name->setPlaceholderText("anyone: relatives are added around them");
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        QPushButton* ok = buttons->addButton("Create…", QDialogButtonBox::AcceptRole);
        ok->setEnabled(false);
        auto form = new QFormLayout(&dlg);
        form->addRow("First person", name);
        form->addRow("Title of the tree", title);
        form->addRow(buttons);
        dlg.setMinimumWidth(460);
        connect(name, &QLineEdit::textChanged, &dlg, [ok](const QString& t) { ok->setEnabled(!t.trimmed().isEmpty()); });
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        if (runBox(dlg) != QDialog::Accepted) return;
        QString p = QFileDialog::getSaveFileName(over, "New family tree", (from ? QFileInfo(from->path).absolutePath() : startDir()) + "/family.json", FILE_FILTER);
        if (p.isEmpty()) return;
        if (QFileInfo(p).suffix().isEmpty()) p += ".json";
        if (model.isOpen() && QFileInfo(p).absoluteFilePath() == model.path) {
            QMessageBox::warning(over, "Cannot create file", p + " is the cladogram you have open. Please choose another name.");
            return;
        }
        QSaveFile f(p);
        const QByteArray bytes = FamilyEdit(FamilyEdit::blank(title->text().trimmed(), name->text().trimmed())).toJson();
        if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
            QMessageBox::warning(over, "Cannot create file", "Cannot write " + p);
            return;
        }
        openPath(p);
    }

    void fileNew(bool sample = false) {
        const QString p = askSavePath("New cladogram", startDir() + "/cladogram.json");
        if (p.isEmpty()) return;
        std::unique_ptr<Node> tree = sample ? sampleTree() : nullptr;
        if (!tree) {
            QInputDialog in(this);
            in.setWindowTitle("New cladogram");
            in.setLabelText("Name of the root clade:");
            in.setTextValue("Root");
            if (runBox(in) != QDialog::Accepted) return;
            const QString name = in.textValue().trimmed();
            tree = Node::make(name.isEmpty() ? "Root" : name);
        }
        switched(model.create(p, std::move(tree)), "Cannot create file");
    }

    // Export the view or the whole tree as PNG (saved or copied) or SVG. Image
    // sizes are capped by Canvas::exportSize; SVGs too large to open are refused.
    void fileExport() {
        if (!model.isOpen()) return;
        QSettings st;
        QDialog dlg(this);
        dlg.setWindowTitle("Export image");
        auto group = [&](const char* title, QStringList labels, int checked) {
            auto box = new QGroupBox(title);
            auto row = new QHBoxLayout(box);
            auto g = new QButtonGroup(box);
            for (int i = 0; i < labels.size(); ++i) {
                auto b = new QRadioButton(labels[i]);
                g->addButton(b, i);
                row->addWidget(b);
            }
            row->addStretch();
            g->button(std::clamp(checked, 0, int(labels.size()) - 1))->setChecked(true);
            return std::pair(box, g);
        };
        const auto [areaBox, area] = group("Area", {"Current view", "Whole tree"}, st.value("export/whole", false).toBool());
        const auto [formatBox, format] = group("Format", {"PNG", "SVG"}, st.value("export/svg", false).toBool());
        const auto [scaleBox, scale] = group("Resolution", {"1x", "2x", "4x"}, st.value("export/scale", 1).toInt());
        auto transparent = new QCheckBox("Transparent background");
        transparent->setChecked(st.value("export/transparent", false).toBool());
        auto info = new QLabel;
        info->setWordWrap(true);
        info->setStyleSheet(colorCss(T.dim));
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        QPushButton* save = buttons->addButton("Save…", QDialogButtonBox::AcceptRole);
        QPushButton* copy = buttons->addButton("Copy to clipboard", QDialogButtonBox::ActionRole);
        save->setDefault(true);
        auto v = new QVBoxLayout(&dlg);
        for (QWidget* w : std::initializer_list<QWidget*>{areaBox, formatBox, scaleBox, transparent, info, buttons}) v->addWidget(w);

        const double factors[] = {1, 2, 4};
        auto showInfo = [&] {
            const bool whole = area->checkedId() == 1, svg = format->checkedId() == 1;
            const int n = canvas->exportCount(whole);
            scaleBox->setEnabled(!svg);
            copy->setEnabled(!svg);
            QString text;
            bool ok = true;
            if (svg && n > MAX_SVG_CLADES) {
                text = QString("This would put %L1 clades in one SVG; most programs cannot open SVGs that large (the limit "
                               "is %L2). Collapse some clades, zoom in, or export a PNG.").arg(n).arg(MAX_SVG_CLADES);
                ok = false;
            } else if (svg) {
                const auto e = canvas->exportSize(whole, 1);
                text = QString("%1 × %2, %L3 clades.").arg(e.w).arg(e.h).arg(n);
            } else {
                const double want = factors[scale->checkedId()];
                const auto e = canvas->exportSize(whole, want);
                text = QString("%L1 × %L2 pixels%3").arg(e.pw).arg(e.ph)
                           .arg(e.factor < want - 1e-9 ? ", reduced to keep the image within memory." : ".");
                if (n > SLOW_EXPORT_CLADES) text += QString(" Drawing %L1 clades may take a few seconds.").arg(n);
            }
            info->setText(text);
            save->setEnabled(ok);
        };
        for (QButtonGroup* g : {area, format, scale}) connect(g, &QButtonGroup::idClicked, &dlg, showInfo);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        bool toClipboard = false;
        connect(copy, &QPushButton::clicked, &dlg, [&] { toClipboard = true; dlg.accept(); });
        showInfo();
        if (runBox(dlg) != QDialog::Accepted || !model.isOpen()) return;

        const bool whole = area->checkedId() == 1, svg = format->checkedId() == 1 && !toClipboard;
        const double factor = factors[scale->checkedId()];
        st.setValue("export/whole", whole);
        st.setValue("export/svg", format->checkedId() == 1);
        st.setValue("export/scale", scale->checkedId());
        st.setValue("export/transparent", transparent->isChecked());

        const QString base = QFileInfo(model.path).completeBaseName();
        QString p;
        if (!toClipboard) {
            p = QFileDialog::getSaveFileName(this, "Export image", startDir() + "/" + base + (svg ? ".svg" : ".png"),
                                             svg ? "SVG image (*.svg)" : "PNG image (*.png)");
            if (p.isEmpty()) return;
            if (QFileInfo(p).suffix().isEmpty()) p += svg ? ".svg" : ".png";
        }
        QApplication::setOverrideCursor(Qt::WaitCursor);
        bool ok = false;
        if (svg) {
            const auto e = canvas->exportSize(whole, 1);
            QSvgGenerator gen;
            gen.setFileName(p);
            gen.setSize(QSize(e.w, e.h));
            gen.setViewBox(QRect(0, 0, e.w, e.h));
            gen.setTitle(base);
            QPainter painter;
            if ((ok = painter.begin(&gen))) canvas->renderTo(painter, e.w, e.h, whole, transparent->isChecked());
            ok = painter.end() && ok;
        } else {
            const auto e = canvas->exportSize(whole, factor);
            QImage img(e.pw, e.ph, QImage::Format_ARGB32_Premultiplied);
            if (!img.isNull()) {
                img.fill(Qt::transparent);
                img.setDevicePixelRatio(e.factor);
                QPainter painter(&img);
                canvas->renderTo(painter, e.w, e.h, whole, transparent->isChecked());
                painter.end();
                if (toClipboard) QGuiApplication::clipboard()->setImage(img);
                ok = toClipboard || img.save(p);
            }
        }
        QApplication::restoreOverrideCursor();
        model.status = !ok ? (p.isEmpty() ? QString("Cannot make the image") : "Cannot write " + p)
                     : toClipboard ? QString("Copied the image to the clipboard") : "Exported " + p;
        updateHud();
    }

    void fileSaveAs() {
        if (!model.isOpen()) return;
        const QString p = askSavePath("Save cladogram as", model.path);
        if (!p.isEmpty()) switched(model.saveAs(p), "Cannot save file", false);
    }

    void addRecent(const QString& p) {
        QSettings s;
        QStringList r = s.value("recent").toStringList();
        r.removeAll(p);
        r.prepend(p);
        s.setValue("recent", r.mid(0, MAX_RECENT));
        s.setValue("lastFile", p);
    }

    void rebuildRecentMenu() {
        recentMenu->clear();
        QStringList r = QSettings().value("recent").toStringList();
        r.erase(std::remove_if(r.begin(), r.end(), [](const QString& p) { return !QFile::exists(p); }), r.end());
        if (r.isEmpty()) {
            recentMenu->addAction("(none)")->setEnabled(false);
            return;
        }
        for (const QString& p : r) recentMenu->addAction(p, this, [this, p] { openPath(p); });
        recentMenu->addSeparator();
        recentMenu->addAction("Clear list", this, [] { QSettings().remove("recent"); });
    }

    // ---- UI state: drop stale ids, then sync panel, actions and HUD
    void refresh() {
        if (!model.find(canvas->cutId)) canvas->cutId.clear();
        Node* s = sel();
        if (!s) canvas->selId.clear();
        Node* cut = model.find(canvas->cutId);
        s ? panel->setNode(s) : panel->clearNode();
        for (auto a : {aAdd, aEdit, aColor, aFocus}) a->setEnabled(s);
        aCollapse->setEnabled(s && !s->kids.empty());
        aCollapse->setText(s && s->collapsed ? "Expand (C)" : "Collapse (C)");
        aDelete->setEnabled(s && s->parent);
        aSister->setEnabled(s && s->parent);
        aCut->setEnabled(s && s->parent);
        aPaste->setEnabled(s && cut && !cut->contains(s));
        aSaveAs->setEnabled(model.isOpen());
        aExport->setEnabled(model.isOpen());
        canvas->update();
        updateHud();
    }

    void updateHud() {
        QString cut, params;
        if (Node* c = model.find(canvas->cutId)) cut = QString("   ✂ cut: %1 (select target, V)").arg(c->name);
        if (canvas->lay.style == Layout::Standard)
            params = QString("   spread %1°   shrink %2   curl %3")
                         .arg(qRound(canvas->lay.spread / DEG))
                         .arg(canvas->lay.shrink, 0, 'f', 2)
                         .arg(canvas->lay.curl, 0, 'f', 2);
        hud->setText(QString("%1   zoom %2%3   nodes %4%5   |   %6")
                         .arg(Layout::styleName(canvas->lay.style), canvas->zoomText(), params)
                         .arg(canvas->lay.count())
                         .arg(cut, model.status));
    }

    void undoRedo(const QString& err) {
        if (err.isEmpty()) return;  // treeChanged already refreshed
        model.status = err;
        updateHud();
    }

    // ---- command palette: every menu command, found by typing any part of its name
    void openPalette() {
        rebuildRecentMenu();
        struct Cmd { QAction* a; QString label, group; };
        std::vector<Cmd> cmds;
        QSet<QAction*> seen;
        std::function<void(QMenu*, const QString&)> collect = [&](QMenu* m, const QString& group) {
            QString sub = group;
            for (QAction* a : m->actions()) {
                if (a->isSeparator()) {
                    if (!a->text().isEmpty()) sub = group + " › " + a->text();  // a section
                    continue;
                }
                const QString text = QString(a->text()).remove('&');
                if (a->menu()) collect(a->menu(), group + " › " + text);
                else if (!text.isEmpty() && a != aPalette && !seen.contains(a)) {
                    seen.insert(a);
                    cmds.push_back({a, text, sub});
                }
            }
        };
        for (QAction* top : menuBar()->actions())
            if (top->menu()) collect(top->menu(), QString(top->text()).remove('&'));

        QDialog dlg(this);
        dlg.setWindowTitle("Command palette");
        dlg.resize(560, 420);
        auto input = new QLineEdit;
        input->setPlaceholderText("Type a command…");
        auto list = new QTreeWidget;
        list->setColumnCount(3);
        list->setHeaderHidden(true);
        list->setRootIsDecorated(false);
        list->setFocusPolicy(Qt::NoFocus);
        auto v = new QVBoxLayout(&dlg);
        v->addWidget(input);
        v->addWidget(list, 1);

        QAction* chosen = nullptr;
        auto fill = [&] {
            list->clear();
            const QStringList words = input->text().trimmed().toLower().split(' ', Qt::SkipEmptyParts);
            const QString q = words.join(' ');
            struct Hit { std::tuple<bool, int, size_t> key; const Cmd* c; };
            std::vector<Hit> hits;
            for (size_t i = 0; i < cmds.size(); ++i) {
                const QString label = cmds[i].label.toLower(), hay = label + ' ' + cmds[i].group.toLower();
                if (!std::all_of(words.begin(), words.end(), [&](const QString& w) { return hay.contains(w); })) continue;
                const int at = q.isEmpty() ? 0 : int(label.indexOf(q));
                const int rank = at == 0 ? 0 : at > 0 && !label[at - 1].isLetterOrNumber() ? 1 : at > 0 ? 2 : 3;
                hits.push_back({{!cmds[i].a->isEnabled(), rank, i}, &cmds[i]});
            }
            std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.key < b.key; });
            for (const Hit& h : hits) {
                auto it = new QTreeWidgetItem(list, {(h.c->a->isChecked() ? "✓ " : "") + h.c->label, h.c->group,
                                                     h.c->a->shortcut().toString(QKeySequence::NativeText)});
                it->setData(0, Qt::UserRole, QVariant::fromValue(static_cast<QObject*>(h.c->a)));
                it->setForeground(1, T.dim);
                it->setForeground(2, T.dim);
                if (!h.c->a->isEnabled()) it->setDisabled(true);
            }
            for (int c = 0; c < 3; ++c) list->resizeColumnToContents(c);
            for (int i = 0; i < list->topLevelItemCount(); ++i)
                if (!list->topLevelItem(i)->isDisabled()) { list->setCurrentItem(list->topLevelItem(i)); break; }
        };
        auto choose = [&](QTreeWidgetItem* it) {
            if (!it || it->isDisabled()) return;
            chosen = qobject_cast<QAction*>(it->data(0, Qt::UserRole).value<QObject*>());
            dlg.accept();
        };
        // Up/Down move through the list while typing; Enter runs the command.
        KeyHook hook([&](QKeyEvent* e) {
            const int k = e->key();
            if (k == Qt::Key_Return || k == Qt::Key_Enter) { choose(list->currentItem()); return true; }
            if (k != Qt::Key_Up && k != Qt::Key_Down) return false;
            QTreeWidgetItem* it = list->currentItem();
            do it = it ? (k == Qt::Key_Down ? list->itemBelow(it) : list->itemAbove(it)) : list->topLevelItem(0);
            while (it && it->isDisabled());
            if (it) list->setCurrentItem(it);
            return true;
        });
        input->installEventFilter(&hook);
        connect(input, &QLineEdit::textChanged, &dlg, fill);
        connect(list, &QTreeWidget::itemActivated, &dlg, [&](QTreeWidgetItem* it) { choose(it); });
        connect(list, &QTreeWidget::itemClicked, &dlg, [&](QTreeWidgetItem* it) { choose(it); });
        fill();
        input->setFocus();
        if (runBox(dlg) == QDialog::Accepted && chosen) chosen->trigger();
    }

    // ---- clade actions
    // Dialogs run a nested event loop during which an external reload may
    // replace the tree, so nodes are re-looked-up by id afterwards.

    enum class Next { Done, Daughter, Sister };
    // Qt reports Shift+Tab as Backtab.
    static bool isShiftTab(const QKeyEvent* e) {
        return (e->key() == Qt::Key_Backtab || e->key() == Qt::Key_Tab) && e->modifiers() == Qt::ShiftModifier;
    }

    struct NewClade { QString name, info; QStringList images; Next next; };

    // Name (and info) of one new clade. Enter in the name or Add: add it and
    // stop; Shift+Enter: add it, then a daughter of it; Shift+Tab: add it, then a
    // sister. Tab moves on to the info as usual.
    // An empty name, Esc or Cancel stops.
    std::optional<NewClade> askNewClade(const QString& parentName) {
        QDialog dlg(this);
        dlg.setWindowTitle("New clade");
        dlg.resize(560, 380);
        auto nameEdit = new QLineEdit;
        auto infoEdit = new QPlainTextEdit;
        infoEdit->setPlaceholderText("(no info)");
        auto hint = new QLabel("Enter or Add: add it and stop   ·   Shift+Enter: add it, then a daughter of it   ·   "
                               "Shift+Tab: add it, then a sister   ·   Tab: to the info   ·   Esc: stop");
        hint->setWordWrap(true);
        hint->setStyleSheet(colorCss(T.dim));
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        QPushButton* sister = buttons->addButton("Add, then a sister", QDialogButtonBox::ActionRole);
        QPushButton* daughter = buttons->addButton("Add, then a daughter", QDialogButtonBox::ActionRole);
        QPushButton* add = buttons->addButton("Add", QDialogButtonBox::AcceptRole);
        for (QPushButton* b : {sister, daughter, add}) b->setAutoDefault(false);
        auto form = new QVBoxLayout(&dlg);
        form->addWidget(new QLabel(QString("New clade under '%1':").arg(parentName)));
        form->addWidget(nameEdit);
        form->addSpacing(6);
        form->addWidget(new QLabel("Info:"));
        form->addWidget(infoEdit, 1);
        auto pics = new PicStrip(&dlg, {}, {nameEdit, infoEdit});
        form->addWidget(pics);
        form->addWidget(hint);
        form->addWidget(buttons);

        Next next = Next::Done;
        auto finish = [&](Next n) {
            next = n;
            nameEdit->text().trimmed().isEmpty() ? dlg.reject() : dlg.accept();
        };
        KeyHook hook([&](QKeyEvent* e) {
            const auto mods = e->modifiers();
            if (isShiftTab(e)) { finish(Next::Sister); return true; }
            if (mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) return false;
            if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
                finish(mods & Qt::ShiftModifier ? Next::Daughter : Next::Done);
                return true;
            }
            return false;
        });
        nameEdit->installEventFilter(&hook);
        KeyHook infoHook([&](QKeyEvent* e) {  // Shift+Tab from the info too
            if (!isShiftTab(e)) return false;
            finish(Next::Sister);
            return true;
        });
        infoEdit->installEventFilter(&infoHook);
        connect(sister, &QPushButton::clicked, &dlg, [&] { finish(Next::Sister); });
        connect(daughter, &QPushButton::clicked, &dlg, [&] { finish(Next::Daughter); });
        connect(add, &QPushButton::clicked, &dlg, [&] { finish(Next::Done); });
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        for (auto seq : {QKeySequence("Ctrl+Return"), QKeySequence("Ctrl+Enter")})
            connect(new QShortcut(seq, &dlg), &QShortcut::activated, &dlg, [&] { finish(Next::Done); });
        nameEdit->setFocus();
        if (runBox(dlg) != QDialog::Accepted) return std::nullopt;
        return NewClade{nameEdit->text().trimmed(), infoEdit->toPlainText(), pics->images, next};
    }

    // Adds clades until the user stops; each is its own undo step. sister:
    // start with a sister of the selection instead of a daughter.
    void actAdd(bool sister = false) {
        Node* n = sel();
        if (!n || (sister && !n->parent)) return;
        QString parentId = sister ? n->parent->id : n->id;
        for (;;) {
            Node* p = model.find(parentId);
            if (!p) return;
            const auto r = askNewClade(p->name);
            if (!r || !(p = model.find(parentId))) return;
            Node* c = p->addChild(Node::make(r->name, r->info));
            c->images = r->images;
            p->collapsed = false;
            canvas->selId = c->id;
            model.commit();
            if (r->next == Next::Done) return;
            if (r->next == Next::Daughter) parentId = c->id;
        }
    }

    // A swatch menu by the cursor (over the tree) or the panel's Colour button.
    void actColor() {
        Node* n = sel();
        if (!n) return;
        const QString id = n->id;
        auto set = [this, id](const QString& c) {
            Node* m = model.find(id);
            if (!m || m->color == c) return;
            m->color = c;
            model.status = c.isEmpty() ? QString("'%1' uses %2 colours").arg(m->name, m->parent ? "its mother clade's" : "the default")
                                       : QString("Coloured '%1'").arg(m->name);
            model.commit();
        };
        static const std::pair<const char*, const char*> SWATCHES[] = {
            {"Red", "#e5534b"}, {"Orange", "#e8913a"}, {"Yellow", "#d9c13b"}, {"Green", "#57ab5a"}, {"Teal", "#39b5a5"},
            {"Blue", "#4f8fe0"}, {"Purple", "#9a6fe0"}, {"Pink", "#e06fb4"}, {"Brown", "#a0704a"}, {"Grey", "#8a8f99"}};
        QMenu m;
        for (const auto& [name, hex] : SWATCHES) {
            QPixmap px(14, 14);
            px.fill(Qt::transparent);
            QPainter pp(&px);
            pp.setRenderHint(QPainter::Antialiasing);
            pp.setPen(T.dim);
            pp.setBrush(QColor(hex));
            pp.drawEllipse(QRectF(0.5, 0.5, 13, 13));
            pp.end();
            QAction* a = m.addAction(QIcon(px), name, this, [set, h = QString(hex)] { set(h); });
            a->setCheckable(true);
            a->setChecked(n->color == hex);
        }
        m.addSeparator();
        m.addAction("Custom colour…", this, [this, set, id] {
            const Node* cur = model.find(id);
            QColorDialog cd(QColor(cur && !cur->color.isEmpty() ? cur->color : "#4f8fe0"), this);
            cd.setWindowTitle("Clade colour");
            if (runBox(cd) == QDialog::Accepted && cd.selectedColor().isValid()) set(cd.selectedColor().name());
        });
        QAction* inherit = m.addAction(n->parent ? "Same as mother clade" : "Default colours", this, [set] { set({}); });
        inherit->setCheckable(true);
        inherit->setChecked(n->color.isEmpty());
        QPoint at = QCursor::pos();
        if (!canvas->underMouse())
            for (auto b : panel->findChildren<QToolButton*>())
                if (b->defaultAction() == aColor && b->isVisible()) at = b->mapToGlobal(b->rect().bottomLeft());
        m.exec(at);
    }

    void actEdit() {
        Node* n = sel();
        if (!n) return;
        const QString id = n->id;
        QDialog dlg(this);
        dlg.setWindowTitle("Edit clade");
        dlg.resize(560, 420);
        auto nameEdit = new QLineEdit(n->name);
        auto infoEdit = new QPlainTextEdit(n->info);
        auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        auto hint = new QLabel("Enter in name or Ctrl+Enter anywhere: OK   ·   Esc: cancel");
        nameEdit->selectAll();
        infoEdit->setPlaceholderText("(no info)");
        hint->setStyleSheet(colorCss(T.dim));
        auto form = new QVBoxLayout(&dlg);
        form->addWidget(new QLabel("Name:"));
        form->addWidget(nameEdit);
        form->addSpacing(6);
        form->addWidget(new QLabel("Info:"));
        form->addWidget(infoEdit, 1);
        auto pics = new PicStrip(&dlg, n->images, {nameEdit, infoEdit});
        form->addWidget(pics);
        form->addWidget(hint);
        form->addWidget(buttons);

        QPushButton* ok = buttons->button(QDialogButtonBox::Ok);
        auto acceptIfValid = [&] { if (ok->isEnabled()) dlg.accept(); };
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        connect(nameEdit, &QLineEdit::textChanged, &dlg, [ok](const QString& t) { ok->setEnabled(!t.trimmed().isEmpty()); });
        connect(nameEdit, &QLineEdit::returnPressed, &dlg, acceptIfValid);
        for (auto seq : {QKeySequence("Ctrl+Return"), QKeySequence("Ctrl+Enter")})
            connect(new QShortcut(seq, &dlg), &QShortcut::activated, &dlg, acceptIfValid);
        nameEdit->setFocus();
        if (runBox(dlg) != QDialog::Accepted || !(n = model.find(id))) return;

        const QString newName = nameEdit->text().trimmed(), newInfo = infoEdit->toPlainText();
        if (newName.isEmpty() || (newName == n->name && newInfo == n->info && pics->images == n->images)) return;
        n->name = newName;
        n->info = newInfo;
        n->images = pics->images;
        model.commit();
    }

    void actCollapse() {
        Node* n = sel();
        if (!n || n->kids.empty()) return;
        n->collapsed = !n->collapsed;
        model.commit();
    }

    void actDelete() {
        Node* n = sel();
        if (!n) return;
        if (const int inside = n->countDesc(); n->parent && inside + 1 > CONFIRM_DELETE_OVER) {
            const QString id = n->id;
            QMessageBox box(QMessageBox::Warning, "Delete clades", QString("Delete '%1'?").arg(n->name),
                            QMessageBox::Cancel, this);
            box.setInformativeText(QString("This deletes %1 clades: '%2' and the %3 inside it. You can undo it with Ctrl+Z.")
                                       .arg(inside + 1).arg(n->name).arg(inside));
            QPushButton* del = box.addButton("Delete", QMessageBox::DestructiveRole);
            box.setDefaultButton(QMessageBox::Cancel);
            runBox(box);
            if (box.clickedButton() != del || !(n = model.find(id))) return;
        }
        const QString parentId = n->parent ? n->parent->id : QString();
        const QString err = model.removeSubtree(n);
        if (err.isEmpty()) canvas->selId = parentId;
        else model.status = err;
        refresh();
    }

    void actCut() {
        Node* n = sel();
        if (!n) return;
        if (!n->parent) {
            model.status = "Cannot cut the root clade";
        } else {
            canvas->cutId = n->id;
            model.status = QString("Cut '%1' (+%2 descendants) — select a new parent and press V")
                               .arg(n->name).arg(n->countDesc());
        }
        refresh();
    }

    void actPaste() {
        Node* target = sel();
        Node* cut = model.find(canvas->cutId);
        if (!target || !cut) return;
        const QString name = cut->name, tname = target->name;
        if (const QString err = model.moveSubtree(cut, target); !err.isEmpty()) {
            model.status = err;
        } else {
            canvas->selId = std::exchange(canvas->cutId, QString());
            model.status = QString("Moved '%1' under '%2'").arg(name, tname);
        }
        refresh();
    }
};

// Layout and painting recurse once per tree level, so an 8 MB stack overflows
// around depth 10-30k. Re-exec once with a larger limit (reserved lazily).
static void ensureBigStack(char** argv) {
#ifdef Q_OS_UNIX
    const rlim_t want = rlim_t(1) << 30;  // 1 GiB
    rlimit rl;
    if (getenv("TREEFERN_STACK") || getrlimit(RLIMIT_STACK, &rl) || rl.rlim_cur == RLIM_INFINITY || rl.rlim_cur >= want)
        return;
    rl.rlim_cur = rl.rlim_max == RLIM_INFINITY ? want : std::min(want, rl.rlim_max);
    if (setrlimit(RLIMIT_STACK, &rl)) return;
    setenv("TREEFERN_STACK", "1", 1);
    execv("/proc/self/exe", argv);  // Linux; elsewhere fall back to argv[0]
    execvp(argv[0], argv);          // on failure, carry on with the old limit
#endif
}

int main(int argc, char** argv) {
    ensureBigStack(argv);
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("TreeFern");
    QCoreApplication::setApplicationName("TreeFern");
    app.setStyle("Fusion");  // MainWindow applies the dark / light palette on top

    MainWindow w;
    w.setWindowTitle("TreeFern");
    w.show();

    const QStringList args = app.arguments();
    if (args.size() > 1) w.openOrCreate(args[1]);
    else if (const QString last = QSettings().value("lastFile").toString();
             (last.isEmpty() || !QFile::exists(last) || !w.openPath(last)) && !w.startupPrompt())
        return 0;
    return app.exec();
}

#include "main.moc"
