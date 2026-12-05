// File inputs' FileList (File API section 5, HTML 4.10.5.1.18), and
// drag and drop's DataTransfer and DragEvent (HTML 6.11).

#include "bindings/drag.h"

#include "bindings/script_host.h"
#include "build/bindings/impl.h"

namespace bindings {

namespace {

BrowserHooks& hooks() { return current_script_host()->hooks; }

std::u16string lowered(std::u16string s) {
    for (char16_t& c : s)
        if (c >= 'A' && c <= 'Z') c += 0x20;
    return s;
}

// getData and setData's format: lowercased, "text" as text/plain and
// "url" as text/uri-list.
std::u16string normalised(const std::u16string& format) {
    std::u16string f = lowered(format);
    if (f == u"text") return u"text/plain";
    if (f == u"url") return u"text/uri-list";
    return f;
}

// A file input's FileList for each selection: one per list, kept until
// the page goes, so the same object comes back until the list changes.
constexpr int kFilesKind = 1000;

}  // namespace

void FileList::trace(js::Tracer& t) {
    for (File* f : files)
        if (f->wrapper) t.mark(f->wrapper);
}

void DataTransfer::trace(js::Tracer& t) {
    if (store->files && store->files->wrapper) t.mark(store->files->wrapper);
    if (empty_files && empty_files->wrapper) t.mark(empty_files->wrapper);
}

FileList* make_file_list(const std::vector<ChosenFile>& chosen) {
    auto* list = new FileList;
    for (const ChosenFile& c : chosen) {
        auto* f = new File;
        f->hooks = &hooks();
        f->uuid = c.uuid;
        f->size = c.size;
        f->type = c.type;
        f->name = c.name;
        f->last_modified = c.last_modified;
        // Its wrapper keeps it, and the list's trace keeps the wrapper.
        wrap(f, &kInfo_File);
        list->files.push_back(f);
    }
    return list;
}

void select_files(forms::InputElement& input, const std::vector<ChosenFile>& files) {
    std::vector<std::u32string> names;
    for (const ChosenFile& f : files) names.push_back(to_dom(f.name));
    input.set_file_names(std::move(names));
    cached<FileList>(&input, kFilesKind + input.files_generation(), [&] { return make_file_list(files); });
    hooks().rendering_needed();
    // Then input, then change, in a task (HTML 4.10.5.1.18).
    forms::InputElement* target = &input;
    current_script_host()->queue_task([target] {
        Event* e = make_event(&kInfo_Event, u"input", true, false);
        e->composed = true;
        dispatch(*e, *target);
        fire(u"change", *target, true);
    });
}

// ---- FileList ----

File* FileList_item(FileList& self, uint32_t index) { return index < self.files.size() ? self.files[index] : nullptr; }
uint32_t FileList_get_length(FileList& self) { return static_cast<uint32_t>(self.files.size()); }

FileList* HTMLInputElement_get_files(forms::InputElement& self) {
    if (self.type() != forms::InputType::File) return nullptr;
    return cached<FileList>(&self, kFilesKind + self.files_generation(), [] { return new FileList; });
}

// ---- draggable (HTML 6.11.6) ----

// true or false as it says; otherwise, an img or a link with an href.
bool HTMLElement_get_draggable(dom::Element& self) {
    auto v = self.attribute(U"draggable");
    std::u32string value;
    if (v)
        for (char32_t c : *v) value += c >= 'A' && c <= 'Z' ? c + 0x20 : c;
    if (value == U"true") return true;
    if (value == U"false") return false;
    return self.is_html(U"img") || (self.is_html(U"a") && self.has_attribute(U"href"));
}
void HTMLElement_set_draggable(dom::Element& self, bool value) {
    self.set_attribute(U"draggable", value ? U"true" : U"false");
}

// ---- DataTransfer (HTML 6.11.3) ----

DataTransfer* DataTransfer_construct() {
    auto* d = new DataTransfer;
    d->store->effect_allowed = u"none";
    return d;
}

std::u16string DataTransfer_get_dropEffect(DataTransfer& self) { return self.drop_effect; }
void DataTransfer_set_dropEffect(DataTransfer& self, std::u16string value) {
    if (value == u"none" || value == u"copy" || value == u"link" || value == u"move") self.drop_effect = value;
}

std::u16string DataTransfer_get_effectAllowed(DataTransfer& self) { return self.store->effect_allowed; }
void DataTransfer_set_effectAllowed(DataTransfer& self, std::u16string value) {
    static const char16_t* const allowed[] = {u"none", u"copy", u"copyLink", u"copyMove", u"link",
                                              u"linkMove", u"move", u"all", u"uninitialized"};
    if (self.mode != DataTransfer::Mode::ReadWrite) return;
    for (const char16_t* a : allowed)
        if (value == a) self.store->effect_allowed = value;
}

std::vector<std::u16string> DataTransfer_get_types(DataTransfer& self) {
    std::vector<std::u16string> types;
    for (const auto& [type, data] : self.store->items) types.push_back(type);
    if (self.store->has_files) types.push_back(u"Files");
    return types;
}

std::u16string DataTransfer_getData(DataTransfer& self, std::u16string format) {
    if (self.mode == DataTransfer::Mode::Protected) return u"";
    std::u16string f = normalised(format);
    bool url = lowered(format) == u"url";
    for (const auto& [type, data] : self.store->items) {
        if (type != f) continue;
        if (!url) return data;
        // The first URL in the list, its comment lines skipped.
        size_t start = 0;
        while (start < data.size()) {
            size_t end = data.find(u"\r\n", start);
            std::u16string line = data.substr(start, end == std::u16string::npos ? std::u16string::npos : end - start);
            if (!line.empty() && line[0] != '#') return line;
            if (end == std::u16string::npos) break;
            start = end + 2;
        }
        return u"";
    }
    return u"";
}

void DataTransfer_setData(DataTransfer& self, std::u16string format, std::u16string data) {
    if (self.mode != DataTransfer::Mode::ReadWrite) return;
    std::u16string f = normalised(format);
    for (auto& [type, value] : self.store->items)
        if (type == f) {
            value = std::move(data);
            return;
        }
    self.store->items.push_back({f, std::move(data)});
}

void DataTransfer_clearData(DataTransfer& self, std::optional<std::u16string> format) {
    if (self.mode != DataTransfer::Mode::ReadWrite) return;
    if (!format) {
        self.store->items.clear();
        return;
    }
    std::u16string f = normalised(*format);
    std::erase_if(self.store->items, [&](const auto& item) { return item.first == f; });
}

// Empty but in a drop, when the files are known.
FileList* DataTransfer_get_files(DataTransfer& self) {
    if (self.mode != DataTransfer::Mode::Protected && self.store->files) return self.store->files;
    if (!self.empty_files) {
        self.empty_files = new FileList;
        wrap(self.empty_files, &kInfo_FileList);
    }
    return self.empty_files;
}

void DataTransfer_setDragImage(DataTransfer& self, dom::Element* image, int32_t x, int32_t y) {
    if (self.mode != DataTransfer::Mode::ReadWrite) return;
    self.store->image = image;
    self.store->image_x = x;
    self.store->image_y = y;
}

// ---- DragEvent ----

DataTransfer* DragEvent_get_dataTransfer(Event& self) { return self.data_transfer; }

Event* DragEvent_construct(std::u16string type, const dict::DragEventInit& init) {
    Event* e = MouseEvent_construct(type, init);
    e->info = &kInfo_DragEvent;
    e->data_transfer = init.dataTransfer;
    return e;
}

}  // namespace bindings
