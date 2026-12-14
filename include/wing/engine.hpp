#pragma once
#include "hardware.hpp"
#include "profiles.hpp"
namespace wing {
struct ApplyResult { bool ok=false; bool confirmation_required=false; std::string transaction_id,message; json details=json::object(); };
class ApplyEngine {
 Hardware& hardware_;
 fs::path root_;
public:
 ApplyEngine(Hardware& hardware, fs::path root);
 json preflight(const Profile& profile, const json& monitor, const json& mappings) const;
 ApplyResult apply(const Profile& profile, bool automatic=false);
 ApplyResult test_mapping(const std::string& monitor_id, const std::string& control_name, const json& mapping);
 json capture_snapshot(const std::string& monitor_id);
 Outcome confirm(const std::string& transaction_id);
 Outcome revert(const std::string& transaction_id);
 Outcome restore_snapshot(const json& snapshot);
 static int watchdog(const fs::path& journal_path, DWORD owner_pid, const std::string& expected_transaction_id = {});
};
json diff_snapshots(const json& before, const json& after);
// mappings.json: {schema_version:1,monitors:{id:{control:{code:16,validated:false,values:{},minimum:0,maximum:100}}}}. Unknown/unvalidated controls block writes.
}
