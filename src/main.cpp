#include "synctoy/directory_scanner.h"
#include "synctoy/snapshot_store.h"
#include "synctoy/sync_preview.h"

#include "execution_preview.h"

#include <algorithm>
#include <iostream>
#include <string>
#include <string_view>

namespace
{

namespace fs = std::filesystem;
using namespace synctoy;

const char* entry_type_name(synctoy::EntryType type)
{
    switch (type)
    {
    case synctoy::EntryType::regular_file:
        return "File";
    case synctoy::EntryType::directory:
        return "Directory";
    case synctoy::EntryType::symlink:
        return "Symlink";
    case synctoy::EntryType::other:
        return "Other";
    case synctoy::EntryType::reparse_point:
        return "Reparse point";
    }

    return "Unknown";
}

const char* scan_operation_name(synctoy::ScanOperation operation)
{
    switch (operation)
    {
    case synctoy::ScanOperation::inspect_entry:
        return "inspect entry";
    case synctoy::ScanOperation::enumerate_directory:
        return "enumerate directory";
    case synctoy::ScanOperation::open_directory:
        return "open directory";
    case synctoy::ScanOperation::read_file_size:
        return "read file size";
    case synctoy::ScanOperation::read_last_write_time:
        return "read modification time";
    }

    return "unknown operation";
}

int run_scan(const fs::path& root)
{
    const auto result = scan_directory(root);

    if (result.root_error)
    {
        std::cerr << "Cannot scan root directory";
        if (!result.issues.empty())
            std::cerr << " (" << scan_operation_name(result.issues.front().operation) << ')';
        std::cerr << ": " << result.root_error.message() << '\n';
        return 2;
    }

    for (const auto& entry : result.entries)
    {
        std::cout << entry_type_name(entry.type)
                  << "  " << entry.relative_path.string();

        if (entry.size)
            std::cout << "  " << *entry.size << " bytes";

        if (entry.last_write_time)
            std::cout << "  [timestamp available]";

        std::cout << '\n';
    }

    for (const auto& issue : result.issues)
    {
        std::cerr << "Warning: "
                  << issue.relative_path.string()
                  << " (" << scan_operation_name(issue.operation) << ")"
                  << ": " << issue.error.message() << '\n';
    }

    for (const auto& directory : result.incomplete_directories)
    {
        std::cerr << "Incomplete directory: "
                  << (directory.empty() ? "." : directory.string())
                  << '\n';
    }

    std::cout << "\nEntries: " << result.entries.size()
              << "\nIssues: " << result.issues.size()
              << "\nScan complete: " << (result.complete() ? "yes" : "no")
              << '\n';

    return result.complete() ? 0 : 3;
}

void usage(std::ostream& out)
{
    out << "Usage:\n"
           "  synctoy-ng scan <directory>\n"
           "  synctoy-ng preview <synchronize|echo|contribute> <store> <pair-id>\n"
           "                    <left-root> <left-identity> <right-root> <right-identity>\n"
           "  synctoy-ng sync <synchronize|echo|contribute> <store> <pair-id>\n"
           "                 <left-root> <left-identity> <right-root> <right-identity> <coordinator>\n"
           "  sync: install files, create directories or remove empty directories after reviewing the preview and entering YES.\n"
           "  synctoy-ng recover <store> <coordinator> [--resume]\n"
           "  synctoy-ng cleanup <store> <coordinator> [--apply]\n"
           "  pair-id: 32 hexadecimal digits. Root and identity arguments must match the stored pair.\n";
}

std::optional<SyncMode> parse_mode(std::u8string_view input)
{
    if (input == u8"synchronize") return SyncMode::synchronize;
    if (input == u8"echo") return SyncMode::echo;
    if (input == u8"contribute") return SyncMode::contribute;
    return std::nullopt;
}

int hex_digit(char8_t ch)
{
    if (ch >= u8'0' && ch <= u8'9') return ch - u8'0';
    if (ch >= u8'a' && ch <= u8'f') return ch - u8'a' + 10;
    if (ch >= u8'A' && ch <= u8'F') return ch - u8'A' + 10;
    return -1;
}

std::optional<PairId> parse_pair_id(std::u8string_view input)
{
    PairId id{};
    if (input.size() != id.size() * 2)
        return std::nullopt;
    bool nonzero = false;
    for (std::size_t i = 0; i < id.size(); ++i)
    {
        const auto high = hex_digit(input[2 * i]);
        const auto low = hex_digit(input[2 * i + 1]);
        if (high < 0 || low < 0)
            return std::nullopt;
        id[i] = static_cast<std::uint8_t>(high * 16 + low);
        nonzero |= id[i] != 0;
    }
    return nonzero ? std::optional{id} : std::nullopt;
}

// Keep untrusted filenames on one line and visibly delimit the path.
void print_path(std::ostream& out, const fs::path& path, bool ascii_only = false)
{
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::u8string text;
    try
    {
        text = path.empty() ? u8"." : path.u8string();
    }
    catch (const fs::filesystem_error&)
    {
        // A Windows filename with an unpaired UTF-16 surrogate can be
        // inventoried but cannot be converted to UTF-8.
        out << '"';
        for (const auto unit : path.native())
        {
            const auto code = static_cast<unsigned>(unit) & 0xFFFF;
            out << "\\u" << hex[code >> 12] << hex[(code >> 8) & 0xF]
                << hex[(code >> 4) & 0xF] << hex[code & 0xF];
        }
        out << '"';
        return;
    }
    out << '"';
    for (const auto byte : text)
    {
        if (byte < 0x20 || byte == 0x7f || (ascii_only && byte > 0x7f))
            out << "\\x" << hex[byte >> 4] << hex[byte & 0xF];
        else
        {
            if (byte == u8'"' || byte == u8'\\')
                out << '\\';
            out << static_cast<char>(byte);
        }
    }
    out << '"';
}

const char* side_name(SyncSide side) { return side == SyncSide::left ? "left" : "right"; }

const char* change_name(const SideChange& change)
{
    switch (change.change)
    {
    case ChangeKind::unchanged: return change.observed == ScanEntryState::absent ? "absent" : "unchanged";
    case ChangeKind::added: return "added";
    case ChangeKind::modified: return "modified";
    case ChangeKind::deleted: return "deleted";
    case ChangeKind::unknown: return "unknown";
    }
    return "unknown";
}

const char* reason_name(PreviewReason reason)
{
    switch (reason)
    {
    case PreviewReason::none: return nullptr;
    case PreviewReason::right_only: return "right-only change in a one-way mode";
    case PreviewReason::deletion_disabled: return "Contribute does not propagate deletions";
    case PreviewReason::both_changed: return "both sides changed";
    case PreviewReason::unknown_scan: return "scan state is unknown";
    case PreviewReason::insufficient_metadata: return "insufficient metadata";
    case PreviewReason::unsupported_type: return "unsupported entry type";
    case PreviewReason::type_mismatch: return "entry types differ";
    case PreviewReason::unsupported_path: return "unsupported path";
    case PreviewReason::name_collision: return "name collision";
    case PreviewReason::unsafe_ancestor: return "unsafe ancestor";
    case PreviewReason::directory_contents: return "directory contains retained or unknown entries";
    case PreviewReason::contribute_preserves_existing: return "Contribute preserves the existing right-hand file";
    case PreviewReason::file_removal_unavailable: return "file removal is not implemented";
    case PreviewReason::directory_removal_unavailable: return "directory removal requires an identity-bound NTFS delete operation";
    case PreviewReason::missing_source_parent: return "the absent source has no verified parent";
    case PreviewReason::read_only_backend: return "writing requires a supported local filesystem for both roots and metadata";
    }
    return nullptr;
}

void print_operation(std::ostream& out, const ProposedOperation& operation)
{
    const auto* target = side_name(operation.target);
    switch (operation.operation)
    {
    case PreviewOperation::copy_file:
        out << "Copy file " << side_name(operation.target == SyncSide::left ? SyncSide::right : SyncSide::left)
            << " -> " << target;
        break;
    case PreviewOperation::create_directory: out << "Create directory on " << target; break;
    case PreviewOperation::remove_file: out << "Remove file from " << target; break;
    case PreviewOperation::remove_empty_directory: out << "Remove empty directory from " << target; break;
    }
}

void print_scan(std::ostream& out, const char* side, const fs::path& root, const PreviewScanDiagnostics& scan)
{
    out << side << " root: ";
    print_path(out, root);
    out << '\n';
    if (scan.root_error)
        out << "  [UNKNOWN] root scan failed: " << scan.root_error.message() << '\n';
    for (const auto& issue : scan.issues)
    {
        out << "  [SCAN ISSUE] ";
        print_path(out, issue.relative_path);
        out << " (" << scan_operation_name(issue.operation) << "): " << issue.error.message() << '\n';
    }
    for (const auto& directory : scan.incomplete_directories)
    {
        out << "  [INCOMPLETE] ";
        print_path(out, directory);
        out << " (unobserved entries are unknown)\n";
    }
}

std::size_t print_entries(std::ostream& out, const SyncPreview& preview, PreviewStatus status, const char* label)
{
    std::size_t count = 0;
    for (const auto& entry : preview.entries)
    {
        if (entry.status != status)
            continue;
        ++count;
        const auto& operation = entry.operation ? entry.operation : entry.unavailable_operation;
        const bool remove_directory = entry.operation
            && entry.operation->operation == PreviewOperation::remove_empty_directory;
        out << '[' << (remove_directory ? "REMOVE DIRECTORY" : label) << "] ";
        if (operation)
        {
            print_operation(out, *operation);
            out << "  ";
        }
        print_path(out, entry.relative_path);
        out << "  left: " << change_name(entry.left) << ", right: " << change_name(entry.right);
        if (const auto* reason = reason_name(entry.reason))
            out << " (" << reason << ')';
        out << '\n';
    }
    return count;
}

void print_installation(const ApprovalBinding& binding, const ApprovedOperation& operation)
{
    fs::path relative;
    for (const auto& component : operation.path)
        relative /= fs::path(component);
    const auto left_target = operation.target == SyncSide::left;
    const auto& source = left_target ? binding.pair.right : binding.pair.left;
    const auto& destination = left_target ? binding.pair.left : binding.pair.right;
    if (operation.kind != ExecutionOperation::remove_empty_directory)
    {
        print_path(std::cout, fs::absolute(fs::path(source.location)) / relative, true);
        std::cout << " -> ";
    }
    print_path(std::cout, fs::absolute(fs::path(destination.location)) / relative, true);
}

int execute_installations(const fs::path& coordinator, const fs::path& store, const detail::InstallationApproval& plan)
{
    std::optional<ExecutionApproval> conflict_approval;
#ifdef _WIN32
    const auto candidates = plan.approval.operations();
    const auto first = std::ranges::find(candidates, ExecutionOperation::replace_file, &ApprovedOperation::kind);
    if (first != candidates.end())
    {
        conflict_approval.emplace(plan.approval.binding(), std::vector{*first});
        std::cout << "\nNTFS replacement is blocked. This run preserves one conflicting source version. "
                     "All other proposed operations remain pending.\n";
    }
#endif
    const auto& approval = conflict_approval ? *conflict_approval : plan.approval;
    const auto operations = approval.operations();
    if (operations.empty())
        std::cout << "\nApproved scope if confirmed: publish the verified inventories as a new baseline.\n";
    else
        std::cout << "\nApproved scope if confirmed: " << operations.size() << " filesystem operation(s)\n";
    for (const auto& operation : operations)
    {
        if (operation.kind == ExecutionOperation::create_directory
            || operation.kind == ExecutionOperation::remove_empty_directory)
        {
            std::cout << (operation.kind == ExecutionOperation::create_directory
                ? "  [CREATE DIRECTORY] " : "  [REMOVE DIRECTORY] ");
            print_installation(approval.binding(), operation);
            std::cout << '\n';
            continue;
        }
        std::cout << (conflict_approval ? "  [CONFLICT COPY] "
            : operation.kind == ExecutionOperation::replace_file ? "  [REPLACE] " : "  [CREATE] ");
        print_installation(approval.binding(), operation);
        const auto& source = std::get<ExpectedPresent>(operation.source.observation);
        std::cout << " (" << source.content->size << " bytes";
        if (conflict_approval)
            std::cout << "; save source in execution coordinator; leave destination untouched";
        else if (const auto* previous = std::get_if<ExpectedPresent>(&operation.destination.observation))
            std::cout << "; retain backup of " << previous->content->size << " bytes";
        std::cout << ")\n";
    }
    std::cout << "Snapshot store: ";
    print_path(std::cout, fs::absolute(store), true);
    std::cout << "\nExecution coordinator: ";
    print_path(std::cout, fs::absolute(coordinator), true);
    std::cout << "\nType YES to execute this exact list: " << std::flush;
    if (!std::cout)
        throw ExecutionJournalError("cannot display the approval prompt");

    std::string confirmation;
    if (!std::getline(std::cin, confirmation) || confirmation != "YES")
    {
        std::cout << "Cancelled. No changes were made.\n";
        return 4;
    }

    const auto run = detail::new_execution_run_id();
    ExecutionJournalSession session(coordinator, store, approval.binding(), plan.coordinator);
    if (session.recovery_required())
    {
        std::cerr << "Execution blocked by an unfinished journal. Inspect the previous run before starting another.\n";
        return 5;
    }
    session.start(run, approval);
    try
    {
        if (conflict_approval)
        {
            session.preserve_replacement_conflict();
            const auto& saved = *session.journal()->conflict();
            std::cout << "Conflict copy secured: ";
            print_path(std::cout, fs::absolute(coordinator) / fs::path(saved.name), true);
            std::cout << "\nReason: " << conflict_reason_name(saved.reason)
                      << ". Destination and snapshot unchanged. Manual resolution is required.\n";
            return 5;
        }
        for (std::size_t i = 0; i < operations.size(); ++i)
        {
            const auto kind = operations[i].kind;
            const bool replace = kind == ExecutionOperation::replace_file;
            std::cout << '[' << i + 1 << '/' << operations.size()
                      << (replace ? "] Replacing " : kind == ExecutionOperation::create_directory
                          ? "] Creating directory " : kind == ExecutionOperation::remove_empty_directory
                          ? "] Removing empty directory " : "] Creating ");
            print_installation(approval.binding(), operations[i]);
            std::cout << '\n' << std::flush;
            auto checked = session.prepare_operation(i);
            if (replace)
                (void)session.replace_file(checked);
            else if (kind == ExecutionOperation::create_directory)
                (void)session.create_directory(checked);
            else if (kind == ExecutionOperation::remove_empty_directory)
                session.remove_empty_directory(checked);
            else
                (void)session.install_new_file(checked);
        }
        std::cout << "Verifying both complete inventories...\n" << std::flush;
        const auto result = session.publish(session.verify_result());
        if (const auto* published = std::get_if<Published>(&result))
        {
            std::cout << "Published snapshot generation " << published->generation << ".\n";
            return 0;
        }
        if (const auto* uncertain = std::get_if<PublicationUncertain>(&result))
            std::cerr << "Snapshot publication outcome is uncertain: " << uncertain->cause.message() << '\n';
        else
            std::cerr << "Snapshot publication stopped because the baseline generation changed.\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << "Execution stopped: " << error.what() << '\n';
    }
    std::cerr << "Installed files or directories may remain. Inspect the execution journal before starting another run.\n";
    return 5;
}

int run_preview(const fs::path::value_type* const args[], bool execute = false)
{
    const auto mode_arg = fs::path(args[0]).u8string();
    const auto mode = parse_mode(mode_arg);
    const fs::path store_root(args[1]);
    const auto id = parse_pair_id(fs::path(args[2]).u8string());
    const fs::path left_root(args[3]);
    const fs::path right_root(args[5]);
    // Keep the configured locators exactly as supplied for baseline validation.
    const auto left_location = left_root.u8string();
    const auto right_location = right_root.u8string();
    const auto left_identity = fs::path(args[4]).u8string();
    const auto right_identity = fs::path(args[6]).u8string();
    if (!mode || !id || store_root.empty() || left_location.empty() || right_location.empty()
        || left_identity.empty() || right_identity.empty())
    {
        std::cerr << "Invalid preview arguments. Supply a supported mode, a nonzero pair ID and nonempty paths and identities.\n";
        usage(std::cerr);
        return 1;
    }
    std::error_code error;
    if (left_location == right_location || fs::equivalent(left_root, right_root, error))
    {
        std::cerr << "Invalid preview arguments. Left and right must be different directories.\n";
        return 1;
    }
    const SyncPair pair{*id, {left_location, left_identity}, {right_location, right_identity}};
    const auto baseline = SnapshotStore(store_root).load_latest(pair);
    const auto left = scan_directory(left_root);
    const auto right = scan_directory(right_root);
    const fs::path coordinator = execute ? fs::path(args[7]) : fs::path{};
    const auto backend = detail::preview_backend(store_root, pair, coordinator);
    const auto preview = make_sync_preview(*mode, left, right, baseline ? &*baseline : nullptr, backend);

    std::cout << "Synchronization preview (read-only)\nMode: "
              << std::string(mode_arg.begin(), mode_arg.end()) << "\nBaseline: ";
    if (preview.baseline_generation)
        std::cout << "snapshot generation " << *preview.baseline_generation << '\n';
    else
        std::cout << "first run (no published snapshot)\n";
    print_scan(std::cout, "Left", left_root, preview.left_scan);
    print_scan(std::cout, "Right", right_root, preview.right_scan);
    std::cout << '\n';
    const auto conflicts = print_entries(std::cout, preview, PreviewStatus::conflict, "CONFLICT");
    const auto blocked = print_entries(std::cout, preview, PreviewStatus::blocked, "BLOCKED");
    const auto proposed = print_entries(std::cout, preview, PreviewStatus::proposed, "PROPOSED");
    const auto no_action = print_entries(std::cout, preview, PreviewStatus::no_action, "NO ACTION");
    std::cout << "\nSummary: " << proposed << " proposed, " << conflicts << " conflicts, "
              << blocked << " blocked, " << no_action << " without action.\n";
    if (!execute)
        return conflicts || blocked || !left.complete() || !right.complete() ? 3 : 0;
    if (!detail::is_installation_preview(preview))
    {
        std::cerr << "Execution refused. The entire preview must be resolved and contain only directory creations, empty directory removals or regular-file installations.\n";
        return 3;
    }
    if (proposed == 0 && preview.entries.empty())
    {
        std::cout << "No new regular files to create, files to replace or directories to change.\n";
        return 0;
    }
    if (backend == PreviewBackend::read_only)
    {
        std::cerr << "Execution refused. Snapshot publication requires a supported local filesystem.\n";
        return 3;
    }
    if (coordinator.empty())
    {
        std::cerr << "Supply an existing local execution coordinator directory.\n";
        return 1;
    }
    const auto plan = detail::approve_installations(coordinator, store_root, pair, *mode, baseline, left, right);
    return execute_installations(coordinator, store_root, plan);
}

const char* journal_state_name(ExecutionRunState state)
{
    switch (state)
    {
    case ExecutionRunState::active: return "active";
    case ExecutionRunState::publishing: return "publication intent recorded";
    case ExecutionRunState::publication_failed: return "publication failed";
    case ExecutionRunState::publication_uncertain: return "publication uncertain";
    case ExecutionRunState::committed: return "committed";
    case ExecutionRunState::cancelled: return "cancelled";
    }
    return "unknown";
}

const char* recovery_state_name(RecoveryOperationState state)
{
    switch (state)
    {
    case RecoveryOperationState::unstarted: return "UNSTARTED";
    case RecoveryOperationState::staged: return "STAGING VERIFIED";
    case RecoveryOperationState::creation_intent: return "DIRECTORY CREATION INTENT";
    case RecoveryOperationState::removal_intent: return "DIRECTORY REMOVAL INTENT";
    case RecoveryOperationState::removed: return "REMOVAL VERIFIED";
    case RecoveryOperationState::installed: return "INSTALLATION VERIFIED";
    case RecoveryOperationState::completed: return "COMPLETED";
    case RecoveryOperationState::uncertain: return "UNCERTAIN";
    case RecoveryOperationState::conflict_copy: return "CONFLICT COPY";
    }
    return "UNKNOWN";
}

void print_id(const std::array<std::uint8_t, 16>& id)
{
    constexpr std::string_view hex = "0123456789abcdef";
    for (const auto byte : id)
        std::cout << hex[byte >> 4] << hex[byte & 0x0f];
}

std::string generation_name(std::optional<std::uint64_t> generation)
{
    return generation ? std::to_string(*generation) : "none (first run)";
}

int run_recovery(const fs::path& store, const fs::path& coordinator, bool resume)
{
    if (store.empty() || coordinator.empty())
    {
        usage(std::cerr);
        return 1;
    }

    try
    {
        ExecutionJournalSession session(coordinator, store, ExecutionSessionMode::recovery_only);
        const auto* journal = session.journal();
        if (!journal)
        {
            std::cout << "No execution journal found.\n";
            return 0;
        }
        const auto& binding = journal->approval().binding();
        std::cout << "Run ";
        print_id(journal->run_id());
        std::cout << " (" << journal_state_name(journal->state()) << ")\nPair: ";
        print_id(binding.pair.id);
        std::cout << "\nRecorded recovery attempts: " << journal->recovery_attempts() << '\n';
        if (journal->terminal())
        {
            std::cout << "No unfinished execution.\n";
            return 0;
        }

        const auto assessment = session.assess_recovery();
        std::cout << "Approved previous generation: " << generation_name(binding.previous_generation)
                  << "\nObserved CURRENT: " << (assessment.current_read
                     ? generation_name(assessment.current_generation) : "unknown") << '\n';
        for (std::size_t index = 0; index < assessment.operations.size(); ++index)
        {
            const auto& report = assessment.operations[index];
            const auto& operation = journal->approval().operations()[index];
            std::cout << index + 1 << ". [" << recovery_state_name(report.state) << "] ";
            if (installs_object(operation.kind) || operation.kind == ExecutionOperation::remove_empty_directory)
            {
                std::cout << (operation.kind == ExecutionOperation::replace_file ? "Replace "
                    : operation.kind == ExecutionOperation::create_directory ? "Create directory "
                    : operation.kind == ExecutionOperation::remove_empty_directory ? "Remove empty directory " : "Create ");
                print_installation(binding, operation);
            }
            else
                std::cout << "Unsupported journal operation";
            std::cout << "\n   " << report.reason << '\n';
        }
        if (const auto& conflict = journal->conflict())
        {
            std::cout << "Conflict artifact: ";
            print_path(std::cout, fs::absolute(coordinator) / fs::path(conflict->name), true);
            std::cout << "\nReason: " << conflict_reason_name(conflict->reason) << '\n';
            if (conflict->target_error)
                std::cout << "Target Win32 error: " << *conflict->target_error << '\n';
            if (conflict->copy_error)
                std::cout << "Copy Win32 error: " << *conflict->copy_error << '\n';
        }
        if (assessment.disposition == RecoveryDisposition::blocked)
        {
            std::cerr << "Recovery blocked: " << assessment.reason << "\nThe open journal continues to block new runs.\n";
            return 5;
        }

        std::cout << (assessment.disposition == RecoveryDisposition::confirm_conflict_copy
            ? "Eligible to confirm the conflict copy. The destination and snapshot will remain unchanged.\n"
            : assessment.disposition == RecoveryDisposition::confirm_publication
                ? "Eligible to confirm the publication already visible in CURRENT.\n"
                : "Eligible to continue the listed run and publish after full verification.\n");
        if (!resume)
            return 0;

        std::cout << "Type YES to authorize this recovery: " << std::flush;
        if (!std::cout)
            throw ExecutionJournalError("cannot display the recovery prompt");
        std::string confirmation;
        if (!std::getline(std::cin, confirmation) || confirmation != "YES")
        {
            std::cout << "Recovery cancelled. No changes were made.\n";
            return 4;
        }

        if (assessment.disposition == RecoveryDisposition::confirm_conflict_copy)
        {
            session.confirm_conflict_copy(assessment);
            std::cout << "Conflict copy verified and secured. Manual resolution remains required.\n";
            return 5;
        }
        std::cout << "Rechecking the approved recovery and recording the attempt...\n" << std::flush;
        const auto result = session.resume_recovery(assessment);
        if (const auto* published = std::get_if<Published>(&result))
        {
            std::cout << "Recovery complete. Published generation " << published->generation << ".\n";
            return 0;
        }
        if (const auto* uncertain = std::get_if<PublicationUncertain>(&result))
            std::cerr << "Snapshot publication outcome is uncertain: " << uncertain->cause.message() << '\n';
        else
            std::cerr << "Snapshot generation changed during recovery.\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << "Recovery stopped: " << error.what() << '\n';
    }
    std::cerr << "Check the journal and filesystem state before attempting another run.\n";
    return 5;
}

const char* cleanup_disposition_name(CleanupDisposition disposition)
{
    switch (disposition)
    {
    case CleanupDisposition::eligible: return "ELIGIBLE";
    case CleanupDisposition::quarantined: return "QUARANTINED";
    case CleanupDisposition::confirm_absence: return "ABSENT AFTER INTENT";
    case CleanupDisposition::recorded: return "RECORDED";
    }
    return "UNKNOWN";
}

int run_cleanup(const fs::path& store, const fs::path& coordinator, bool apply)
{
    if (store.empty() || coordinator.empty())
    {
        usage(std::cerr);
        return 1;
    }

    try
    {
        ExecutionJournalSession session(coordinator, store, ExecutionSessionMode::recovery_only);
        const auto* journal = session.journal();
        if (!journal)
        {
            std::cout << "No execution journal found.\n";
            return 0;
        }
        const auto assessment = session.assess_cleanup();
        const auto& binding = journal->approval().binding();
        std::cout << "Cleanup for committed run ";
        print_id(assessment.run_id);
        std::cout << " (snapshot generation " << assessment.generation << ")\n";

        bool pending = false;
        bool reconcile_absence = false;
        for (const auto& candidate : assessment.candidates)
        {
            pending |= candidate.disposition != CleanupDisposition::recorded;
            reconcile_absence |= candidate.disposition == CleanupDisposition::confirm_absence;
            std::cout << '[' << cleanup_disposition_name(candidate.disposition) << "] ";
            const auto& root = candidate.side == SyncSide::left ? binding.pair.left : binding.pair.right;
            const auto print = [&](const RelativePath& relative)
            {
                auto path = fs::absolute(fs::path(root.location));
                for (const auto& part : relative)
                    path /= fs::path(part);
                print_path(std::cout, path, true);
            };
            print(candidate.original);
            if (candidate.holding_path)
            {
                std::cout << " via ";
                print(*candidate.holding_path);
            }
            if (candidate.disposition == CleanupDisposition::confirm_absence)
                std::cout << " (acknowledgment only)";
            std::cout << '\n';
        }
        if (!pending)
        {
            std::cout << "No pending cleanup candidates.\n";
            return 0;
        }
        if (!apply)
        {
            std::cout << "Inspection only. Use --apply to confirm cleanup.\n";
            return 0;
        }

        std::cout << (reconcile_absence ? "Type ACK to record this absence without deleting any files: "
                                       : "Type DELETE to confirm this cleanup: ") << std::flush;
        if (!std::cout)
            throw ExecutionJournalError("cannot display the cleanup prompt");
        std::string confirmation;
        if (!std::getline(std::cin, confirmation) || confirmation != (reconcile_absence ? "ACK" : "DELETE"))
        {
            std::cout << "Cleanup cancelled. No changes were made.\n";
            return 4;
        }
        session.cleanup(assessment);
        std::cout << (reconcile_absence ? "Absence recorded. Inspect again before removing remaining files.\n"
                                       : "Cleanup complete. The committed execution journal was retained.\n");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Cleanup blocked or stopped: " << error.what() << '\n';
        return 5;
    }
}

int run_cli(int argc, const fs::path::value_type* const argv[])
{
    try
    {
        const auto command = argc > 1 ? fs::path(argv[1]).u8string() : std::u8string{};
        if (argc == 3 && command == u8"scan")
            return run_scan(fs::path(argv[2]));
        if (argc == 9 && command == u8"preview")
            return run_preview(argv + 2);
        if (argc == 10 && command == u8"sync")
            return run_preview(argv + 2, true);
        if (command == u8"recover" && (argc == 4 || (argc == 5 && fs::path(argv[4]).u8string() == u8"--resume")))
            return run_recovery(fs::path(argv[2]), fs::path(argv[3]), argc == 5);
        if (command == u8"cleanup" && (argc == 4 || (argc == 5 && fs::path(argv[4]).u8string() == u8"--apply")))
            return run_cleanup(fs::path(argv[2]), fs::path(argv[3]), argc == 5);
        if (argc == 2 && (command == u8"--help" || command == u8"-h"))
        {
            usage(std::cout);
            return 0;
        }
        usage(std::cerr);
        return 1;
    }
    catch (const SnapshotFormatError& error)
    {
        std::cerr << "Cannot load snapshot baseline: " << error.what() << '\n';
        return 2;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Cannot complete command: " << error.what() << '\n';
        return 2;
    }
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[])
#else
int main(int argc, char* argv[])
#endif
{
    return run_cli(argc, argv);
}
