#pragma once
#include "model_xml.hpp"
#include <filesystem>

namespace raftdb::workflow::xml {

struct BpmnElement {
 std::string file, id, type;
};

struct BpmnDiagnostic {
 BpmnElement element;
 std::string code, reason;
};

struct BpmnReference {
 BpmnElement owner;
 std::string field, value;
 std::optional<BpmnElement> target;
};

struct BpmnInspection {
 std::vector<BpmnReference> references;
 std::vector<BpmnDiagnostic> diagnostics;
};

struct BpmnDeployment {
 std::optional<Definition> definition;
 std::vector<BpmnDiagnostic> diagnostics;
};

// An editable model version containing the entry document and its relative
// local imports. The XML documents are authoritative until deployment.
class BpmnBundle {
 struct File {
  Doc document;
  std::string target_namespace;
  std::map<std::string,xmlNode*> ids;
  std::set<std::string> duplicate_ids;
  std::vector<std::string> imports;
  std::string source_bytes;
 };

 std::string entry_, version_;
 std::map<std::string,File> files_;
 std::vector<BpmnDiagnostic> import_diagnostics_;

 BpmnBundle(std::string entry, std::string version);
 File& add_document(const std::string& file, std::string source);
 void load_file(const std::filesystem::path& directory, const std::string& file);
 xmlNode* element(const std::string& file, const std::string& id) const;
 std::optional<BpmnElement> resolve(const std::string& file, xmlNode* scope,
                                    const std::string& value, bool qualified) const;

public:
 static BpmnBundle read(const std::filesystem::path& entry, std::string version);
 static BpmnBundle from_source(const std::string& source, std::string version);
 static BpmnBundle from_documents(const std::string& entry, std::string version,
                                  const std::map<std::string,std::string>& documents);
 const std::string& entry() const { return entry_; }
 const std::string& version() const { return version_; }
 void set_name(const std::string& file, const std::string& id, const std::string& name);
 void set_reference(const std::string& file, const std::string& id,
                    const std::string& field, const std::string& value);
 BpmnInspection inspect() const;
 BpmnDeployment deployment() const;
 std::map<std::string,std::string> source_documents() const;
 std::map<std::string,std::string> xml_documents() const;
 void export_to(const std::filesystem::path& directory) const;
};

}
