#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Shard::Editor::GUI{

    class PluginsPanel
    {
        public:
            void Draw(bool* open);

        private:
            enum class Status : uint8_t { Enabled, Disabled, Failed, Pending, NotLoaded };
            enum class Trust : uint8_t { BuiltIn, Signed, Untrusted, Unsigned, Blocked, Unknown };
            enum class Sort : int { LoadOrder, Name, State, Trust, Publisher, Cost };

            struct Entry{
                std::string key;
                std::string id;
                std::string name;
                std::string version;
                std::string kind;
                std::string publisher;
                std::string description;
                Status status = Status::NotLoaded;
                Trust trust = Trust::Unknown;
                uint32_t loadOrder = 0;
                double ms = 0.0;
                int score = 0;
                int rejection = -1;
            };

            std::vector<Entry> CollectEntries() const;
            std::vector<Entry> FilterAndSort(const std::vector<Entry>& all) const;

            void DrawHeader();
            void DrawMessage();
            void DrawPluginsTab();
            void DrawToolbar(const std::vector<Entry>& all);
            void DrawFilterPopup(const std::vector<Entry>& all);
            void DrawList(const std::vector<Entry>& entries);
            void DrawRow(const Entry& entry);
            void DrawDetails(const std::vector<Entry>& all);
            void DrawRecordDetails(const Entry& entry);
            void DrawRejectionDetails(const Entry& entry);
            void DrawTrustTab();
            void DrawProblemsTab();
            int CountProblems() const;

            void SetEnabled(const std::string& id, bool enabled);
            void Reload(const std::string& id);
            void AskUninstall(const std::string& id);
            void AskTrust(const std::string& publisher, const std::string& key);
            void AskUntrust(const std::string& publisher);
            void Report(bool isError, const std::string& message);
            void Select(const std::string& key);

            void OpenImportDialog(bool bundle, bool folder);
            void ProcessImports();
            void ResetFilters();
            bool HasFilters() const;

            struct ImportQueue{
                std::mutex mutex;
                std::vector<std::string> paths;
                bool bundle = false;
                bool pending = false;
                std::string lastFolder;
            };

            std::shared_ptr<ImportQueue> m_Imports = std::make_shared<ImportQueue>();
            char m_InstallOnly[256] = {};
            char m_Search[128] = {};
            char m_NewPublisher[128] = {};
            char m_NewKey[80] = {};
            uint32_t m_HiddenStatus = 0;
            uint32_t m_HiddenTrust = 0;
            std::vector<std::string> m_HiddenKinds;
            bool m_ShowBuiltIn = true;
            Sort m_Sort = Sort::LoadOrder;
            bool m_Descending = false;
            std::string m_Selected;
            bool m_ShowPluginsTab = false;
            std::string m_LastMessage;
            bool m_LastMessageIsError = false;
    };
}
