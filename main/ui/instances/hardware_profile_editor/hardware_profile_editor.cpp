#include "hardware_profile_editor.hpp"


#include "hardware_profile_editor.hpp"
#include "../../../src/module.hpp"

#include <string>

namespace ModuleUI {

namespace fs = std::filesystem;
using Json = HardwareProfile::Json;

HardwareProfile::HardwareProfile(const std::string &path) {
  fs::path p(path);
  m_File = (p.extension() == ".json") ? p : p / "hardware_profile.json";
  vxe::log_info("HardwareProfile: {}", m_File.string());
  Load();
}

Json::json_pointer HardwareProfile::Ptr(const std::string &key) {
  std::string out;
  size_t start = 0;
  while (start <= key.size() && !key.empty()) {
    size_t end = key.find('.', start);
    if (end == std::string::npos)
      end = key.size();
    std::string token = key.substr(start, end - start);
    std::string escaped;
    for (char c : token) {
      if (c == '~')
        escaped += "~0";
      else if (c == '/')
        escaped += "~1";
      else
        escaped += c;
    }
    out += "/" + escaped;
    start = end + 1;
  }
  return Json::json_pointer(out);
}

bool HardwareProfile::Load() {
  m_UndoStack.clear();
  m_RedoStack.clear();
  m_Data = Json::object();

  std::error_code ec;
  bool regenerate = false;

  if (!fs::exists(m_File, ec)) {
    spdlog::info("Profile not found, creating: {}", m_File.string());
    regenerate = true;
  } else {
    std::ifstream in(m_File, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
    in.close();

    if (content.find_first_not_of(" \t\r\n") == std::string::npos) {
      spdlog::warn("Profile is empty, regenerating: {}", m_File.string());
      regenerate = true;
    } else {
      Json parsed = Json::parse(content, nullptr, false);
      if (parsed.is_discarded() || !parsed.is_object()) {
        fs::path bak = m_File;
        bak += ".bak";
        fs::copy_file(m_File, bak, fs::copy_options::overwrite_existing, ec);
        spdlog::warn("Profile invalid, backup in {}, regenerating",
                     bak.string());
        regenerate = true;
      } else {
        m_Data = std::move(parsed);
        spdlog::info("Profile loaded: {}", m_File.string());
      }
    }
  }

  m_Revision = m_SavedRevision = ++m_Counter;
  return regenerate ? Save() : true;
}
bool HardwareProfile::Save() {
  fs::path tmp = m_File;
  tmp += ".tmp";
  std::error_code ec;

  if (m_File.has_parent_path())
    fs::create_directories(m_File.parent_path(), ec);

  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      spdlog::error("Cannot write: {}", tmp.string());
      return false;
    }
    out << m_Data.dump(2);
    out.flush();
    if (!out) {
      spdlog::error("Write failed: {}", tmp.string());
      return false;
    }
  }

  fs::rename(tmp, m_File, ec);
  if (ec) {
    fs::remove(m_File, ec);
    ec.clear();
    fs::rename(tmp, m_File, ec);
    if (ec) {
      spdlog::error("Rename failed: {}", ec.message());
      return false;
    }
  }

  m_SavedRevision = m_Revision;
  spdlog::info("Profile saved: {}", m_File.string());
  return true;
}

bool HardwareProfile::Has(const std::string &key) const {
  try {
    return m_Data.contains(Ptr(key));
  } catch (const std::exception &) {
    return false;
  }
}

Json HardwareProfile::GetJson(const std::string &key) const {
  try {
    return m_Data.at(Ptr(key));
  } catch (const std::exception &) {
    return Json();
  }
}

size_t HardwareProfile::Size(const std::string &key) const {
  Json v = GetJson(key);
  return (v.is_array() || v.is_object()) ? v.size() : 0;
}

std::vector<std::string> HardwareProfile::Keys(const std::string &key) const {
  std::vector<std::string> out;
  Json v = GetJson(key);
  if (v.is_object())
    for (auto it = v.begin(); it != v.end(); ++it)
      out.push_back(it.key());
  return out;
}

bool HardwareProfile::Commit(Json next) {
  if (next == m_Data)
    return false;

  m_UndoStack.push_back({std::move(m_Data), m_Revision});
  if (m_UndoStack.size() > kMaxHistory)
    m_UndoStack.pop_front();
  m_RedoStack.clear();

  m_Data = std::move(next);
  m_Revision = ++m_Counter;
  return true;
}

bool HardwareProfile::Set(const std::string &key, Json value) {
  try {
    Json next = m_Data;
    next[Ptr(key)] = std::move(value);
    return Commit(std::move(next));
  } catch (const std::exception &e) {
    spdlog::error("Set '{}' failed: {}", key, e.what());
    return false;
  }
}

bool HardwareProfile::Remove(const std::string &key) {
  try {
    auto ptr = Ptr(key);
    if (ptr.empty() || !m_Data.contains(ptr))
      return false;

    Json next = m_Data;
    Json &parent = next.at(ptr.parent_pointer());
    std::string last = ptr.back();
    if (parent.is_object())
      parent.erase(last);
    else if (parent.is_array())
      parent.erase(parent.begin() + std::stoul(last));
    else
      return false;
    return Commit(std::move(next));
  } catch (const std::exception &e) {
    spdlog::error("Remove '{}' failed: {}", key, e.what());
    return false;
  }
}

bool HardwareProfile::Push(const std::string &key, Json value) {
  try {
    Json next = m_Data;
    Json &node = next[Ptr(key)];
    if (node.is_null())
      node = Json::array();
    if (!node.is_array())
      return false;
    node.push_back(std::move(value));
    return Commit(std::move(next));
  } catch (const std::exception &e) {
    spdlog::error("Push '{}' failed: {}", key, e.what());
    return false;
  }
}

bool HardwareProfile::Insert(const std::string &key, size_t index, Json value) {
  try {
    Json next = m_Data;
    Json &node = next[Ptr(key)];
    if (node.is_null())
      node = Json::array();
    if (!node.is_array())
      return false;
    if (index > node.size())
      index = node.size();
    node.insert(node.begin() + index, std::move(value));
    return Commit(std::move(next));
  } catch (const std::exception &e) {
    spdlog::error("Insert '{}' failed: {}", key, e.what());
    return false;
  }
}

bool HardwareProfile::Undo() {
  if (m_UndoStack.empty())
    return false;
  m_RedoStack.push_back({std::move(m_Data), m_Revision});
  m_Data = std::move(m_UndoStack.back().data);
  m_Revision = m_UndoStack.back().revision;
  m_UndoStack.pop_back();
  return true;
}

bool HardwareProfile::Redo() {
  if (m_RedoStack.empty())
    return false;
  m_UndoStack.push_back({std::move(m_Data), m_Revision});
  m_Data = std::move(m_RedoStack.back().data);
  m_Revision = m_RedoStack.back().revision;
  m_RedoStack.pop_back();
  return true;
}

HardwareProfileEditorAppWindow::HardwareProfileEditorAppWindow(
    const std::string &path, const std::string &name) {
  m_AppWindow_ = std::make_shared<Cherry::AppWindow>(name, name);
  m_Profile = std::make_unique<HardwareProfile>(path);

  m_AppWindow_->SetIcon(
      eFusion::get_path("assets/resources/icons/mcu_simple.png"));

  m_AppWindow_->SetLeftMenubarCallback([this]() { menubar(); });
  m_AppWindow_->SetSaveMode(true);

  m_AppWindow_->m_CloseCallback = [=]() {
    Cherry::DeleteAppWindow(m_AppWindow_);
    m_AppWindow_->SetVisibility(false);
  };

  this->ctx = vxe::get_current_context();
  Sync();
}

  HardwareProfileChild *HardwareProfileEditorAppWindow::get_child(const std::string &child_name) {
    auto it = std::find_if(childs_.begin(), childs_.end(), [&child_name](const HardwareProfileChild &child) {
      return child.Name == child_name;
    });
    if (it != childs_.end()) {
      return &(*it);
    }
    return nullptr;
  }

std::shared_ptr<Cherry::AppWindow> &
HardwareProfileEditorAppWindow::GetAppWindow() {
  return m_AppWindow_;
}

std::shared_ptr<HardwareProfileEditorAppWindow>
HardwareProfileEditorAppWindow::Create(const std::string &path,
                                       const std::string &name) {
  auto instance = std::shared_ptr<HardwareProfileEditorAppWindow>(
      new HardwareProfileEditorAppWindow(path, name));
  instance->SetupRenderCallback();
  return instance;
}

void HardwareProfileEditorAppWindow::SetupRenderCallback() {
  auto self = shared_from_this();
  m_AppWindow_->SetRenderCallback([self]() {
    if (self) {
      self->render();
    }
  });
}

void HardwareProfileEditorAppWindow::Sync() {
  m_AppWindow_->SetSaved(!m_Profile->IsDirty());
}

bool HardwareProfileEditorAppWindow::SetValue(const std::string &key,
                                              Json value) {
  bool changed = m_Profile->Set(key, std::move(value));
  Sync();
  return changed;
}

bool HardwareProfileEditorAppWindow::RemoveValue(const std::string &key) {
  bool changed = m_Profile->Remove(key);
  Sync();
  return changed;
}

bool HardwareProfileEditorAppWindow::PushValue(const std::string &key,
                                               Json value) {
  bool changed = m_Profile->Push(key, std::move(value));
  Sync();
  return changed;
}

bool HardwareProfileEditorAppWindow::InsertValue(const std::string &key,
                                                 size_t index, Json value) {
  bool changed = m_Profile->Insert(key, index, std::move(value));
  Sync();
  return changed;
}

bool HardwareProfileEditorAppWindow::Undo() {
  bool done = m_Profile->Undo();
  Sync();
  return done;
}

bool HardwareProfileEditorAppWindow::Redo() {
  bool done = m_Profile->Redo();
  Sync();
  return done;
}

bool HardwareProfileEditorAppWindow::Save() {
  bool done = m_Profile->Save();
  Sync();
  return done;
}

void HardwareProfileEditorAppWindow::menubar() {
    CherryGUI::SetCursorPosX(CherryGUI::GetCursorPosX() + 3.0f);
    CherryNextComponent.SetProperty("padding_y", "6.0f");
    CherryNextComponent.SetProperty("padding_x", "10.0f");

    if (CherryKit::ButtonImageText(
            "Save", GetPath("resources/imgs/icons/misc/icon_add.png"))
            .GetDataAs<bool>("isClicked")) {
       Save();
    }

    CherryGUI::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    CherryGUI::PushStyleColor(ImGuiCol_Separator, Cherry::HexToRGBA("#444444AA"));
    CherryGUI::Separator();
    CherryGUI::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2, 12));

    CherryNextComponent.SetProperty("color_border", "#00000000");
    CherryNextComponent.SetProperty("color_border_hovered", "#00000000");
    CherryNextComponent.SetProperty("color_border_pressed", "#00000000");
    CherryNextComponent.SetProperty("padding_y", "6.0f");
    if (CherryKit::ButtonImageText(
            "Undo", GetPath("resources/imgs/icons/misc/icon_save.png"))
            .GetDataAs<bool>("isClicked")) {
    	Undo();
    }
    
    CherryNextComponent.SetProperty("color_border", "#00000000");
    CherryNextComponent.SetProperty("color_border_hovered", "#00000000");
    CherryNextComponent.SetProperty("color_border_pressed", "#00000000");
    CherryNextComponent.SetProperty("padding_y", "6.0f");
    if (CherryKit::ButtonImageText(
            "Redo", GetPath("resources/imgs/icons/misc/icon_save.png"))
            .GetDataAs<bool>("isClicked")) {
    	Redo();
    }
}

void HardwareProfileEditorAppWindow::shortcuts() {
  if (!CherryGUI::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
    return;

  ImGuiIO &io = CherryGUI::GetIO();
  if (!io.KeyCtrl)
    return;

  if (CherryGUI::IsKeyPressed(ImGuiKey_S, false))
    Save();
  else if (CherryGUI::IsKeyPressed(ImGuiKey_Z) && !io.KeyShift)
    Undo();
  else if (CherryGUI::IsKeyPressed(ImGuiKey_Y) ||
           (CherryGUI::IsKeyPressed(ImGuiKey_Z) && io.KeyShift))
    Redo();
}

void HardwareProfileEditorAppWindow::render() { 
	shortcuts(); 
	
    const float minPaneWidth = 50.0f;
    const float splitterWidth = 1.5f;

    std::string label = "left_pane" + m_AppWindow_->m_Name;
    CherryGUI::PushStyleColor(ImGuiCol_ChildBg, Cherry::HexToRGBA("#35353535"));
    CherryGUI::PushStyleColor(ImGuiCol_Border, Cherry::HexToRGBA("#00000000"));
    CherryGUI::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    CherryGUI::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0.0f, 0.0f));
    CherryGUI::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    CherryGUI::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    CherryGUI::BeginChild(label.c_str(), ImVec2(left_panel_width_, 0), true, 0);

    CherryGUI::SetCursorPosY(CherryGUI::GetCursorPosY() + 5.0f);
    CherryGUI::SetCursorPosX(CherryGUI::GetCursorPosX() + 5.0f);
    CherryGUI::Image(Cherry::GetTexture(Cherry::GetPath("resources/imgs/settings_banner.png")), ImVec2(280, 142));

    // CherryStyle::SetPadding(7.0f);

    for (const auto &child : childs_) {
      if (child.Name == selected_child_name_) {
        // opt.hex_text_idle = "#FFFFFFFF";
      } else {
        // opt.hex_text_idle = "#A9A9A9FF";
      }
      std::string child_name;

      if (child.Name.rfind("?loc:", 0) == 0) {
        std::string localeName = child.Name.substr(5);
        child_name = Cherry::GetLocale(localeName) + "####" + localeName;
      } else {
        child_name = child.Name;
      }

      CherryNextComponent.SetProperty("color_bg", "#00000000");
      CherryNextComponent.SetProperty("color_border", "#00000000");
      CherryNextComponent.SetProperty("padding_x", "2");
      CherryNextComponent.SetProperty("padding_y", "2");
      CherryNextComponent.SetProperty("size_x", "20");
      CherryNextComponent.SetProperty("size_y", "20");
      CherryGUI::SetCursorPosX(CherryGUI::GetCursorPosX() + 7.5f);
      if (CherryKit::ButtonImageText(CherryID(child_name), child_name.c_str(), child.LogoPath).GetData("isClicked") ==
          "true") {
        selected_child_name_ = child.Name;
      }
    }

    CherryGUI::EndChild();
    CherryGUI::PopStyleVar(4);
    CherryGUI::PopStyleColor(2);

    CherryGUI::SameLine();
    CherryGUI::BeginGroup();

    CherryGUI::SetCursorPosX(CherryGUI::GetCursorPosX() + 20.0f);

    if (!selected_child_name_.empty()) {
      CherryGUI::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f, 20.0f));
      CherryGUI::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(20.0f, 20.0f));

      if (CherryGUI::BeginChild(
              "ChildPanel", ImVec2(0, 0), false, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
        auto child = get_child(selected_child_name_);

        if (child) {
          std::function<void()> pannel_render = child->RenderCallback;
          if (pannel_render) {
            pannel_render();
          }
        }
      }
      CherryGUI::EndChild();

      CherryGUI::PopStyleVar(2);
    }

    CherryGUI::EndGroup();
}

}; // namespace ModuleUI