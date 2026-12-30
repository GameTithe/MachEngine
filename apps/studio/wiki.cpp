#include "editor.hpp"
#include "game_project.hpp"

#include <chrono>
#include <format>
#include <utility>

namespace maha::studio {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

Json Editor::WikiOptions::attachment() const
{
    return {{"op", "attach"}, {"directory", external ? directory : ""}, {"automatic", automatic}, {"share", share}};
}

void Editor::wiki_installed(const std::string& op)
{
    const bool switched = op == "open" || op == "create" || op == "refresh";
    if (switched) {
        ++wiki_session_;
        wiki_ = {{"checking", true}};
        wiki_hits_ = wiki_note_ = wiki_graph_ = wiki_sources_ = nullptr;
        wiki_search_.clear();
        wiki_filter_.clear();
        wiki_first_ = 0;
        wiki_focus_note_ = false;
        wiki_focus_audit_ = true;
        wiki_error_.clear();
        link_wiki_ = {};
    }
    game_project_ = game_project_info(document_.root);
    if (game_project_.at("status") == "mismatch" && switched)
        log("게임이 지정한 엔진 버전과 다릅니다. 프로젝트 Wiki에서 버전을 확인하세요.", "W_ENGINE_PIN");
    if (op == "create" && pending_creation_.enabled) {
        link_wiki_ = pending_creation_;
        wiki_queue(pending_creation_.attachment(), op);
    } else if (switched) {
        wiki_queue({{"op", "open"}}, op);
    } else if (wiki_.value("automatic", false) || !wiki_tasks_.empty()) {
        wiki_queue({{"op", "sync"}}, op);
    }
}

Json Editor::wiki_state() const
{
    // Avoid copying document paths, titles and the full checklist into every state/screenshot query.
    auto info = Json::object();
    for (const auto* key : {"checking","local","automatic","share","paused","cached","revision","notes","designs",
        "counts","total","truncated","skipped","verified","updated","writes"})
        if (wiki_.contains(key)) info[key] = wiki_.at(key);
    info["pending"] = !wiki_tasks_.empty();
    info["connected"] = wiki_.value("connected", false);
    info["error"] = !wiki_error_.empty();
    if (info.value("share", false) && wiki_sources_.is_array()) info["sources"] = wiki_sources_;
    return info;
}

void Editor::wiki_queue(Json action, std::string_view event, std::shared_ptr<Query> query)
{
    const auto& op = action.at("op");
    if (wiki_.contains("binding_id") &&
        (op == "settings" || op == "detach" || op == "panel" || op == "manual" || op == "request"))
        action["expected_binding"] = wiki_.at("binding_id");
    auto input = commands::wiki_request(document_.root, document_.saved, std::move(action), event);
    wiki_tasks_.push_back({std::move(input), std::move(query), wiki_session_});
}

void Editor::wiki_query(const std::shared_ptr<Query>& request)
{
    const auto& message = request->message;
    if (closing_ || document_.root.empty()) throw modules::ValidationError("E_PROJECT", "", "게임 프로젝트를 먼저 열어 주세요.");
    if (!message.contains("query") || !message.at("query").is_object())
        throw modules::ValidationError("E_ARGUMENT", "", "문서 명령 형식을 확인하세요.");
    const auto& query = message.at("query");
    const auto op = query.value("op", "");
    const bool context_read = op == "context";
    const bool writes = op == "update" || op == "link";
    if (message.size() != (context_read ? 4 : 2))
        throw modules::ValidationError("E_ARGUMENT", "", "문서 명령의 입력을 확인하세요.");
    if (writes || context_read) {
        const auto& guard = context_read ? message : query;
        if (!guard.contains("expected_revision") || guard.at("expected_revision") != revision())
            throw modules::ValidationError("E_STALE_REVISION", "", "게임 프로젝트 버전이 바뀌었습니다.");
        if (!guard.contains("expected_context") || guard.at("expected_context") != context())
            throw modules::ValidationError("E_STALE_CONTEXT", "", "편집 상태를 다시 확인하세요.");
    }
    if (!wiki_.value("checking", false) && !wiki_.value("share", false)) {
        if (!wiki_.value("connected", false))
            throw modules::ValidationError("E_WIKI_OFF", "", "게임 프로젝트에 Wiki를 먼저 연결하세요.");
        throw modules::ValidationError("E_WIKI_PRIVATE", "", "이 게임의 AI 문서 참조가 꺼져 있습니다.");
    }
    if (wiki_tasks_.size() >= 8 || (writes && (busy() || !wiki_tasks_.empty() || assistant_.valid())))
        throw modules::ValidationError("E_BUSY", "", "진행 중인 Wiki 작업이 끝난 후 다시 시도하세요.");
    // Pipe clients can never supply a directory, bind a project or change the sharing preference.
    wiki_queue({{"op", "request"}, {"query", query}}, "request", request);
}

void Editor::wiki_poll()
{
    if (wiki_worker_.valid() && wiki_worker_.wait_for(0s) == std::future_status::ready) {
        auto job = std::move(wiki_tasks_.front());
        wiki_tasks_.pop_front();
        auto reply = wiki_worker_.get();
        const auto& action = job.input.at("action");
        const bool current = job.session == wiki_session_;
        if (job.query) {
            if (!current) reply = error_reply("E_STALE_CONTEXT", "게임 프로젝트가 바뀌었습니다.");
            const auto& query = action.at("query");
            if (current && reply.at("ok") == false && reply.at("error").value("code", "") == "E_WIKI_BINDING_CHANGED")
                wiki_queue({{"op","status"}}, "resolve");
            if (reply.at("ok") == true && (query.at("op") == "update" || query.at("op") == "link") && wiki_.value("automatic", false))
                wiki_queue({{"op", "sync"}}, "sync");
            job.query->answer.set_value(std::move(reply));
        } else if (current) {
            const auto op = action.at("op");
            const bool config = op == "settings" || op == "attach" || op == "detach";
            if (reply.at("ok") == true) {
                if (op != "status" || job.input.at("trigger").at("event") != "resolve") wiki_error_.clear();
                const auto& result = reply.at("result");
                if (op == "panel") {
                    const auto& type = action.at("query").at("op");
                    if (type == "search") wiki_hits_ = result.at("hits");
                    if (type == "read") {
                        wiki_note_ = result;
                        wiki_graph_ = result.at("graph");
                        wiki_hits_ = result.at("hits");
                        wiki_scroll_top_ = true;
                    }
                } else {
                    const bool changed = wiki_.contains("binding_id") &&
                        wiki_.at("binding_id") != result.value("binding_id", "");
                    if (config || changed) {
                        wiki_hits_ = wiki_note_ = wiki_graph_ = wiki_sources_ = nullptr;
                        wiki_filter_.clear();
                        wiki_first_ = 0;
                        wiki_search_.clear();
                        wiki_focus_note_ = false;
                        wiki_focus_audit_ = op == "attach" || changed;
                        if (!result.value("connected",false)) link_wiki_ = {};
                        touch();
                    } else if (result.value("writes",0) != 0) {
                        wiki_hits_ = wiki_note_ = wiki_graph_ = nullptr;
                    }
                    wiki_ = result;
                    if (wiki_.value("connected", false)) {
                        link_wiki_.directory = wiki_.value("directory", "");
                        link_wiki_.external = !wiki_.value("local", false);
                        link_wiki_.automatic = wiki_.value("automatic", false);
                        link_wiki_.share = wiki_.value("share", false);
                        if (config || op == "manual")
                            log(std::format("프로젝트 Wiki · 문서 {}개 · 변경 {}개", wiki_.value("notes", 0), wiki_.value("writes", 0)));
                    }
                }
            } else {
                const auto& error = reply.at("error");
                const auto message = error.value("message", "Wiki 작업을 확인하세요.");
                if (wiki_error_ != message) log(message, error.value("code", "E_WIKI_IO"));
                wiki_error_ = message;
                wiki_["checking"] = false;
                if (op != "status" && (config || op == "open" || error.value("code","") == "E_WIKI_BINDING_CHANGED"))
                    wiki_queue({{"op","status"}}, "resolve");
            }
            next_wiki_poll_ = Clock::now() + 20s;
        }
    }
    if (wiki_tasks_.empty() && !closing_ && !busy() && !play_.active() && !assistant_.valid() &&
        wiki_.value("connected", false) && Clock::now() >= next_wiki_poll_) {
        wiki_queue({{"op",wiki_.value("automatic",false) ? "sync" : "status"}}, "watch");
    }
    if (!wiki_worker_.valid() && !wiki_tasks_.empty()) {
        const auto& task = wiki_tasks_.front();
        if (task.query && (task.query->expired || task.session != wiki_session_ || closing_)) {
            task.query->answer.set_value(error_reply("E_STALE_CONTEXT", "문서 요청이 만료되었습니다."));
            wiki_tasks_.pop_front();
            return;
        }
        wiki_worker_ = std::async(std::launch::async, [request = task.input] {
            try { return commands::studio_wiki(request); }
            catch (const modules::ValidationError& error) {
                return error_reply(error.code, "Wiki 작업에 실패했습니다. 폴더 권한과 Node.js 24 설치를 확인하세요.");
            } catch (...) {
                return error_reply("E_WIKI_IO", "프로젝트 Wiki를 불러오지 못했습니다.");
            }
        });
    }
}
}
