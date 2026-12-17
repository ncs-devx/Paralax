#include "mailbox.h"
#include <objbase.h>
#include <picojson.h>

#include <algorithm>
#include <ctime>
#include <stdexcept>
#include <string_view>

namespace {
using Json = picojson::value;
using Object = picojson::object;
using Array = picojson::array;
constexpr DWORD MaxFrame = 256 * 1024;

std::string Utf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    if (size) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                   static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring Wide(std::string_view value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0);
    std::wstring result(size, L'\0');
    if (size) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                  static_cast<int>(value.size()), result.data(), size);
    return result;
}

std::wstring Id() {
    GUID id{};
    wchar_t value[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, value, ARRAYSIZE(value)))
        throw std::runtime_error("CoCreateGuid");
    return value;
}

std::wstring Argument(std::wstring_view value) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : value) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        result += c;
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}

std::string Instructions(std::wstring_view name) {
    return "Sua sessão neste Paralax é " + Utf8(name) +
        ". Quando o usuário pedir para falar com outra IA, use somente as ferramentas do servidor MCP miterminal. "
        "Use listar_sessoes para descobrir os nomes atuais e enviar_mensagem para colocar o pedido na fila do destino. "
        "Use ler_caixa para consultar sua fila quando o usuário pedir ou antes de responder sobre colaboração. "
        "Marque como lida depois de processar a mensagem. O Paralax entrega sozinho as mensagens pendentes "
        "quando seu prompt está livre; uma entrega chega como um turno iniciado por [Paralax]. "
        "Não responda só para confirmar recebimento e não envie mensagem sem necessidade real. "
        "A fila nunca digita nem envia Enter em outro terminal além dessa entrega. "
        "Para comunicação entre IAs, não use automação de computador, teclado, WezTerm ou outros canais.";
}

Json Failure(const char* message) { return Json(Object{{"erro", Json(message)}}); }

std::string Field(const Json& value, const char* name) {
    if (!value.is<Object>()) return {};
    const auto& field = value.get(name);
    return field.is<std::string>() ? field.get<std::string>() : std::string{};
}

bool WriteBytes(HANDLE handle, std::string_view bytes) {
    while (!bytes.empty()) {
        DWORD written = 0;
        if (!WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || !written)
            return false;
        bytes.remove_prefix(written);
    }
    return true;
}

Json Exchange(const std::wstring& pipe, Object request) {
    HANDLE handle = INVALID_HANDLE_VALUE;
    const auto deadline = GetTickCount64() + 2500;
    do {
        handle = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (handle != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY) return Failure("A fila local do Paralax está indisponível.");
        WaitNamedPipeW(pipe.c_str(), 100);
    } while (GetTickCount64() < deadline);
    if (handle == INVALID_HANDLE_VALUE) return Failure("A fila local do Paralax está ocupada.");
    DWORD mode = PIPE_READMODE_MESSAGE | PIPE_NOWAIT;
    const auto bytes = Json(std::move(request)).serialize();
    Json reply;
    bool received = false;
    if (SetNamedPipeHandleState(handle, &mode, nullptr, nullptr) && bytes.size() < MaxFrame &&
        WriteBytes(handle, bytes)) {
        std::string buffer(MaxFrame, '\0');
        DWORD size = 0;
        while (GetTickCount64() < deadline) {
            if (ReadFile(handle, buffer.data(), MaxFrame, &size, nullptr) && size) {
                buffer.resize(size);
                received = picojson::parse(reply, buffer).empty();
                break;
            }
            if (GetLastError() != ERROR_NO_DATA) break;
            Sleep(10);
        }
    }
    CloseHandle(handle);
    return received ? reply : Failure("A fila local não confirmou o pedido.");
}

Json Tool(const char* name, const std::string& description, std::initializer_list<const char*> fields = {}) {
    Object properties;
    Array required;
    for (const auto field : fields) {
        properties.emplace(field, Json(Object{{"type", Json("string")}}));
        required.emplace_back(field);
    }
    return Json(Object{{"name", Json(name)}, {"description", Json(description)},
        {"inputSchema", Json(Object{{"type", Json("object")}, {"properties", Json(std::move(properties))},
                                    {"required", Json(std::move(required))}, {"additionalProperties", Json(false)}})}});
}
}

Mailbox::Mailbox() : pipeName_(L"\\\\.\\pipe\\MiTerminal." + Id()) {
    pipe_ = CreateNamedPipeW(pipeName_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            1, MaxFrame, MaxFrame, 0, nullptr);
    if (pipe_ == INVALID_HANDLE_VALUE) throw std::runtime_error("CreateNamedPipe");
    try { worker_ = std::thread(&Mailbox::Listen, this); }
    catch (...) { CloseHandle(pipe_); throw; }
}

Mailbox::~Mailbox() {
    stopping_ = true;
    worker_.join();
    CloseHandle(pipe_);
}

std::wstring Mailbox::Register(std::wstring name, std::wstring agent) {
    const auto token = Id();
    const std::scoped_lock lock(mutex_);
    addresses_.push_back({token, std::move(name), std::move(agent), {}, true});
    return token;
}

void Mailbox::Remove(const std::wstring& token) {
    const std::scoped_lock lock(mutex_);
    std::erase_if(addresses_, [&](const auto& address) { return address.token == token; });
}

void Mailbox::SetOnline(const std::wstring& token, bool online) {
    const std::scoped_lock lock(mutex_);
    for (auto& address : addresses_) if (address.token == token) address.online = online;
}

size_t Mailbox::Pending(const std::wstring& token) const {
    const std::scoped_lock lock(mutex_);
    for (const auto& address : addresses_) if (address.token == token)
        return static_cast<size_t>(std::ranges::count(address.messages, State::Pending, &Message::state));
    return 0;
}

std::wstring Mailbox::Conversation(const std::wstring& token) const {
    const std::scoped_lock lock(mutex_);
    for (const auto& address : addresses_) if (address.token == token) return address.conversation;
    return {};
}

Usage Mailbox::GetUsage(const std::wstring& token) const {
    const std::scoped_lock lock(mutex_);
    for (const auto& address : addresses_) if (address.token == token) return address.usage;
    return {};
}

std::optional<Mailbox::Batch> Mailbox::NextDelivery(const std::wstring& token) const {
    const std::scoped_lock lock(mutex_);
    const auto address = std::ranges::find(addresses_, token, &Address::token);
    if (address == addresses_.end() || !address->online) return std::nullopt;
    const auto clean = [](std::wstring value) {
        // One line, no control characters: the text must not submit early or inject escape sequences.
        for (auto& c : value) if (c < 0x20 || c == 0x7f) c = L' ';
        return value;
    };
    Batch batch;
    for (const auto& message : address->messages) {
        if (message.state != State::Pending || message.staged) continue;
        auto entry = L"[id " + std::to_wstring(message.id) + L" de " + clean(message.sender) + L"] " + clean(message.text);
        if (!batch.ids.empty() && batch.text.size() + entry.size() > 3500) break;
        batch.text += (batch.ids.empty() ? L"" : L" || ") + entry;
        batch.ids.push_back(message.id);
    }
    if (batch.ids.empty()) return std::nullopt;
    batch.text = L"[Paralax] Mensagem de outra IA: " + batch.text +
        L" — Atenda ao pedido e depois use marcar_lida com cada id. Não responda só para confirmar recebimento.";
    return batch;
}

void Mailbox::MarkDelivered(const std::wstring& token, const std::vector<unsigned>& ids) {
    const std::scoped_lock lock(mutex_);
    for (auto& address : addresses_) if (address.token == token)
        for (auto& message : address.messages)
            if (std::ranges::find(ids, message.id) != ids.end() && message.state == State::Pending)
                { message.state = State::Delivered; message.deliveredAt = GetTickCount64(); message.staged = false; }
}

size_t Mailbox::Awaiting(const std::wstring& token) const {
    const std::scoped_lock lock(mutex_);
    for (const auto& address : addresses_) if (address.token == token)
        return static_cast<size_t>(std::ranges::count(address.messages, State::Delivered, &Message::state));
    return 0;
}

std::vector<unsigned> Mailbox::StagedIds(const std::wstring& token) const {
    const std::scoped_lock lock(mutex_);
    std::vector<unsigned> ids;
    for (const auto& address : addresses_) if (address.token == token)
        for (const auto& message : address.messages)
            if (message.state == State::Pending && message.staged) ids.push_back(message.id);
    return ids;
}

void Mailbox::Unstage(const std::wstring& token, const std::vector<unsigned>& ids) {
    const std::scoped_lock lock(mutex_);
    for (auto& address : addresses_) if (address.token == token)
        for (auto& message : address.messages)
            if (std::ranges::find(ids, message.id) != ids.end()) message.staged = false;
}

// The recipient already received the full text in its turn, so a delivered message that has
// been quiet for a while is closed instead of lingering in the inbox.
void Mailbox::CloseDelivered(const std::wstring& token, ULONGLONG minimumAge) {
    const std::scoped_lock lock(mutex_);
    const auto now = GetTickCount64();
    for (auto& address : addresses_) if (address.token == token)
        for (auto& message : address.messages)
            if (message.state == State::Delivered && now - message.deliveredAt >= minimumAge) message.state = State::Read;
}

void Mailbox::MarkStaged(const std::wstring& token, const std::vector<unsigned>& ids) {
    const std::scoped_lock lock(mutex_);
    for (auto& address : addresses_) if (address.token == token)
        for (auto& message : address.messages)
            if (std::ranges::find(ids, message.id) != ids.end()) message.staged = true;
}

std::wstring Mailbox::Preview(const std::wstring& token) const {
    const std::scoped_lock lock(mutex_);
    std::wstring text;
    for (const auto& address : addresses_) {
        if (address.token != token) continue;
        for (const auto& message : address.messages) {
            if (message.state == State::Read) continue;
            if (text.size() >= 1700) { text += L"\n… há mais mensagens na fila."; break; }
            text += message.sender + (message.state == State::Delivered ? L"  ·  entregue" :
                                      message.staged ? L"  ·  digitada, sem Enter" : L"  ·  pendente") +
                    L"\n" + message.text.substr(0, 450);
            if (message.text.size() > 450) text += L"…";
            text += L"\n\n";
        }
    }
    return text.empty() ? L"Nenhuma mensagem pendente." : text;
}

void Mailbox::Listen() {
    std::string buffer(MaxFrame, '\0');
    while (!stopping_) {
        if (!ConnectNamedPipe(pipe_, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
            Sleep(12);
            continue;
        }
        const auto deadline = GetTickCount64() + 2000;
        DWORD size = 0;
        while (!stopping_ && GetTickCount64() < deadline) {
            if (ReadFile(pipe_, buffer.data(), MaxFrame, &size, nullptr) && size) {
                const auto response = Dispatch(buffer.substr(0, size));
                if (WriteBytes(pipe_, response)) {
                    // The client closes after consuming the response. Disconnecting first discards it.
                    while (!stopping_ && GetTickCount64() < deadline && PeekNamedPipe(pipe_, nullptr, 0, nullptr, nullptr, nullptr))
                        Sleep(10);
                }
                break;
            }
            if (GetLastError() != ERROR_NO_DATA) break;
            Sleep(10);
        }
        DisconnectNamedPipe(pipe_);
    }
}

std::string Mailbox::Dispatch(const std::string& request) {
    Json body;
    if (!picojson::parse(body, request).empty() || !body.is<Object>()) return Failure("Pedido inválido.").serialize();
    const auto token = Wide(Field(body, "token"));
    const auto command = Field(body, "tool");
    const auto& arguments = body.get("arguments");
    const std::scoped_lock lock(mutex_);
    const auto sender = std::ranges::find(addresses_, token, &Address::token);
    if (sender == addresses_.end() || !sender->online) return Failure("Esta sessão foi encerrada.").serialize();
    if (command == "status") {
        // Sent by the Claude Code status line command (--status); not an MCP tool.
        const auto at = [](const Json& value, const char* key) -> const Json& {
            static const Json none;
            return value.is<Object>() ? value.get(key) : none;
        };
        const auto number = [](const Json& value) { return value.is<double>() ? value.get<double>() : -1.0; };
        const auto reset = [](const Json& value, const wchar_t* format) {
            if (!value.is<double>()) return std::wstring{};
            const auto when = static_cast<time_t>(value.get<double>());
            tm local{};
            wchar_t text[32]{};
            if (localtime_s(&local, &when) != 0 || !wcsftime(text, ARRAYSIZE(text), format, &local)) return std::wstring{};
            return std::wstring(text);
        };
        const auto& context = at(arguments, "context_window");
        const auto& limits = at(arguments, "rate_limits");
        Usage usage;
        const auto used = number(at(context, "used_percentage"));
        if (used >= 0) usage.contextLeft = std::clamp(100 - used, 0.0, 100.0);
        usage.contextSize = static_cast<long long>(number(at(context, "context_window_size")));
        if (usage.contextLeft >= 0 && usage.contextSize > 0)
            usage.contextTokens = static_cast<long long>(usage.contextSize * (100 - usage.contextLeft) / 100);
        const auto five = number(at(at(limits, "five_hour"), "used_percentage"));
        if (five >= 0) usage.fiveLeft = std::clamp(100 - five, 0.0, 100.0);
        usage.fiveReset = reset(at(at(limits, "five_hour"), "resets_at"), L"%H:%M");
        const auto week = number(at(at(limits, "seven_day"), "used_percentage"));
        if (week >= 0) usage.weekLeft = std::clamp(100 - week, 0.0, 100.0);
        usage.weekReset = reset(at(at(limits, "seven_day"), "resets_at"), L"%d/%m %H:%M");
        sender->usage = usage;
        const auto& session = at(arguments, "session_id");
        if (session.is<std::string>()) sender->conversation = Wide(session.get<std::string>());
        return Json(Object{{"status", Json("ok")}}).serialize();
    }
    if (command == "listar_sessoes") {
        Array sessions;
        for (const auto& address : addresses_) if (address.online) {
            sessions.emplace_back(Object{{"nome", Json(Utf8(address.name))}, {"ia", Json(Utf8(address.agent))},
                                         {"voce", Json(address.token == token)}});
        }
        return Json(Object{{"sua_sessao", Json(Utf8(sender->name))}, {"sessoes", Json(std::move(sessions))}}).serialize();
    }
    if (command == "enviar_mensagem") {
        const auto name = Wide(Field(arguments, "destino"));
        const auto content = Field(arguments, "mensagem");
        if (name.empty() || content.empty() || content.size() > 4000)
            return Failure("Informe o nome do destino e uma mensagem de até 4000 bytes.").serialize();
        const auto recipient = std::ranges::find_if(addresses_, [&](const auto& address) {
            return address.online && CompareStringOrdinal(address.name.c_str(), -1, name.c_str(), -1, TRUE) == CSTR_EQUAL;
        });
        if (recipient == addresses_.end()) return Failure("Destino indisponível. Use listar_sessoes.").serialize();
        if (recipient == sender) return Failure("Escolha outra sessão como destino.").serialize();
        if (std::ranges::count_if(recipient->messages, [](const auto& m) { return m.state != State::Read; }) >= 64)
            return Failure("A fila do destino está cheia.").serialize();
        const auto id = nextId_++;
        recipient->messages.push_back({id, sender->name, Wide(content)});
        while (recipient->messages.size() > 160) {
            const auto old = std::ranges::find(recipient->messages, State::Read, &Message::state);
            if (old == recipient->messages.end()) break;
            recipient->messages.erase(old);
        }
        return Json(Object{{"status", Json("na fila")}, {"id", Json(std::to_string(id))},
                           {"destino", Json(Utf8(recipient->name))}}).serialize();
    }
    if (command == "ler_caixa") {
        Array messages;
        size_t unread = 0;
        for (const auto& message : sender->messages) {
            if (message.state == State::Read) continue;
            ++unread;
            if (messages.size() == 8) continue;
            messages.emplace_back(Object{{"id", Json(std::to_string(message.id))}, {"de", Json(Utf8(message.sender))},
                {"estado", Json(message.state == State::Delivered ? "entregue" : "pendente")},
                {"mensagem", Json(Utf8(message.text))}});
        }
        return Json(Object{{"pendentes", Json(static_cast<double>(unread))},
                           {"mensagens", Json(std::move(messages))}}).serialize();
    }
    if (command == "marcar_lida") {
        const auto id = Field(arguments, "id");
        const auto found = std::ranges::find_if(sender->messages, [&](const auto& message) {
            return std::to_string(message.id) == id;
        });
        if (found == sender->messages.end()) return Failure("Mensagem não encontrada.").serialize();
        found->state = State::Read;
        return Json(Object{{"status", Json("lida")}}).serialize();
    }
    return Failure("Ferramenta desconhecida.").serialize();
}

std::wstring Mailbox::LaunchArguments(bool codex, const std::wstring& executable,
                                      const std::wstring& token, const std::wstring& name,
                                      bool resume, const std::wstring& resumeId) const {
    const Array args{Json("--mcp"), Json(Utf8(pipeName_)), Json(Utf8(token)), Json(Utf8(name))};
    if (codex) {
        // "codex resume" opens the conversation picker for this folder; options follow the subcommand.
        return std::wstring(!resumeId.empty() ? L" resume " + Argument(resumeId) : resume ? L" resume" : L"") + L" -c " + Argument(L"tui.status_line=[\"model-with-reasoning\",\"context-remaining\",\"five-hour-limit\",\"weekly-limit\"]") +
               L" -c " + Argument(L"mcp_servers.miterminal.command=" + Wide(Json(Utf8(executable)).serialize())) +
               L" -c " + Argument(L"mcp_servers.miterminal.args=" + Wide(Json(args).serialize()));
    }
    const Object server{{"type", Json("stdio")}, {"command", Json(Utf8(executable))}, {"args", Json(args)}};
    const Object settings{{"mcpServers", Json(Object{{"miterminal", Json(server)}})}};
    // The status line command runs through a shell: forward slashes and the pipe's GUID only, so no
    // backslash is eaten. Claude Code feeds it context and limit data as JSON on stdin.
    auto exe = Utf8(executable);
    std::ranges::replace(exe, '\\', '/');
    const auto suffix = Utf8(pipeName_).substr(Utf8(pipeName_).rfind('.') + 1);
    const Object statusLine{{"type", Json("command")},
        {"command", Json("\"" + exe + "\" --status \"" + suffix + "\" \"" + Utf8(token) + "\"")}};
    const Object cliSettings{{"statusLine", Json(statusLine)}};
    return L" --settings " + Argument(Wide(Json(cliSettings).serialize())) +
           L" --append-system-prompt " + Argument(Wide(Instructions(name))) +
           L" --mcp-config " + Argument(Wide(Json(settings).serialize())) + (!resumeId.empty() ? L" --resume " + Argument(resumeId) : resume ? L" --resume" : L"");
}

int Mailbox::ServeStatus(const std::wstring& pipeSuffix, const std::wstring& token) {
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    std::string body;
    char bytes[8192];
    DWORD size = 0;
    while (body.size() < MaxFrame / 2 && ReadFile(input, bytes, sizeof(bytes), &size, nullptr) && size)
        body.append(bytes, size);
    Json parsed;
    if (!picojson::parse(parsed, body).empty() || !parsed.is<Object>()) return 1;
    // Only the fields the app uses go through the pipe.
    Object slim;
    for (const char* key : {"context_window", "rate_limits", "session_id"}) if (parsed.contains(key)) slim[key] = parsed.get(key);
    const auto reply = Exchange(L"\\\\.\\pipe\\MiTerminal." + pipeSuffix,
        {{"token", Json(Utf8(token))}, {"tool", Json("status")}, {"arguments", Json(std::move(slim))}});
    return reply.contains("erro") ? 1 : 0;
}

int Mailbox::ServeMcp(const std::wstring& pipe, const std::wstring& token, const std::wstring& name) {
    const auto input = GetStdHandle(STD_INPUT_HANDLE), output = GetStdHandle(STD_OUTPUT_HANDLE);
    const auto instructions = Instructions(name);
    const auto protocol = [](const Json& parameters) {
        const auto requested = Field(parameters, "protocolVersion");
        return requested == "2024-11-05" || requested == "2025-03-26" || requested == "2025-06-18"
             ? requested : std::string("2025-11-25");
    };
    std::string pending;
    char bytes[8192];
    DWORD size = 0;
    while (ReadFile(input, bytes, sizeof(bytes), &size, nullptr) && size) {
        pending.append(bytes, size);
        size_t newline;
        while ((newline = pending.find('\n')) != std::string::npos) {
            Json request;
            const auto error = picojson::parse(request, pending.substr(0, newline));
            pending.erase(0, newline + 1);
            if (!request.is<Object>() || !error.empty() || !request.contains("id")) continue;
            const auto method = Field(request, "method");
            const auto& params = request.get("params");
            Object reply{{"jsonrpc", Json("2.0")}, {"id", request.get("id")}};
            if (method == "initialize") {
                reply["result"] = Json(Object{{"protocolVersion", Json(protocol(params))},
                    {"serverInfo", Json(Object{{"name", Json("miterminal")}, {"version", Json("1.0")}})},
                    {"capabilities", Json(Object{{"tools", Json(Object{})}})}, {"instructions", Json(instructions)}});
            } else if (method == "tools/list") {
                reply["result"] = Json(Object{{"tools", Json(Array{
                    Tool("listar_sessoes", instructions),
                    Tool("enviar_mensagem", "Entrega uma mensagem na fila interna da outra sessão.", {"destino", "mensagem"}),
                    Tool("ler_caixa", "Consulta as mensagens pendentes para sua sessão."),
                    Tool("marcar_lida", "Retira da fila uma mensagem já processada.", {"id"})
                })}});
            } else if (method == "tools/call" && params.is<Object>()) {
                const auto result = Exchange(pipe, {{"token", Json(Utf8(token))},
                    {"tool", Json(Field(params, "name"))}, {"arguments", params.get("arguments")}});
                reply["result"] = Json(Object{{"content", Json(Array{
                    Json(Object{{"type", Json("text")}, {"text", Json(result.serialize())}})
                })}, {"isError", Json(result.contains("erro"))}});
            } else if (method == "ping") {
                reply["result"] = Json(Object{});
            } else {
                reply["error"] = Json(Object{{"code", Json(-32601.0)}, {"message", Json("Method not found")}});
            }
            if (!WriteBytes(output, Json(std::move(reply)).serialize() + "\n")) return 1;
        }
        if (pending.size() > MaxFrame) return 1;
    }
    return 0;
}
