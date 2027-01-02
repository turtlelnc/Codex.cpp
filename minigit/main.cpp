#ifdef MINIGIT_HTTP
#include "remote.h"
#endif
#include "hosted.h"
#include "merge.h"
#include "diff.h"
#include "index.h"
#include "log.h"
#include "tree.h"
#include "untracked.h"
#include "write.h"
#include <cstdlib>

#include <iomanip>
#include <iostream>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {
void print_mode(std::uint32_t mode) {
  std::cout << std::oct << std::setfill('0') << std::setw(6) << mode << std::dec
            << ' ';
}

minigit::TreeEntry at_head(const minigit::Repository &repo,
                           std::string_view path) {
  const auto head = repo.head();
  if (!head.object_id)
    throw minigit::Error("HEAD has no commit");
  const auto root = minigit::resolve_tree_path(repo, *head.object_id, path);
  if (!root)
    throw minigit::Error("Missing object or path in HEAD");
  return *root;
}

void show_file(const minigit::Repository &repo, std::string_view path) {
  const auto entry = at_head(repo, path);
  if (entry.mode != 0100644 && entry.mode != 0100755)
    throw minigit::Error("Expected a regular file in HEAD");
  const auto blob = minigit::read_object(repo, entry.object_id);
  if (!blob || blob->type != minigit::ObjectType::blob)
    throw minigit::Error("Invalid or missing file object");
  std::cout << blob->data;
}

void list_tree(const minigit::Repository &repo, std::string_view path) {
  const auto root = at_head(repo, path);
  if (root.mode != 0040000)
    throw minigit::Error("Expected a directory in HEAD");
  const auto entries = minigit::read_tree(repo, root.object_id);
  if (!entries)
    throw minigit::Error("Missing Git tree");
  for (const auto &entry : *entries) {
    print_mode(entry.mode);
    const auto type = entry.mode == 0040000   ? "tree"
                      : entry.mode == 0160000 ? "commit"
                                              : "blob";
    std::cout << type << ' ' << entry.object_id << '\t' << entry.name << '\0';
  }
}
} // namespace

int main(int argc, char **argv) {
  try {
    if (argc >= 3) {
      const std::string_view command(argv[1]);
#ifdef MINIGIT_HTTP
      if (command == "clone" || command == "fetch" || command == "push")
        return minigit::remote_command(argc, argv);
#endif
      const auto root = std::filesystem::u8path(argv[2]);
      if (command == "init" && argc <= 4) {
        minigit::initialize(root, argc == 4 ? argv[3] : "sha256");
        return 0;
      }
      if (command == "init-bare" && argc <= 4) {
        minigit::initialize_bare(root, argc == 4 ? argv[3] : "main");
        return 0;
      }
      if (command == "branch" && argc == 4) {
        minigit::create_branch(minigit::Repository::open(root), argv[3]);
        return 0;
      }
      if (argc == 4 && (command == "checkout" || command == "merge")) {
        const auto repo = minigit::Repository::open(root);
        if (command == "checkout") minigit::checkout(repo, argv[3]);
        else {
          const auto conflicts = minigit::merge(repo, minigit::resolve_commit(repo, argv[3]), true);
          for (const auto &path : conflicts) std::cerr << "Conflict: " << path << '\n';
          if (!conflicts.empty()) return 1;
        }
        return 0;
      }
      if (command == "add" && argc >= 4) {
        minigit::stage(minigit::Repository::open(root),
                       std::vector<std::string>(argv + 3, argv + argc));
        return 0;
      }
      if (command == "commit" && argc == 4) {
        const auto name = std::getenv("GIT_AUTHOR_NAME"),
                   email = std::getenv("GIT_AUTHOR_EMAIL");
        if (!name || !email)
          throw minigit::Error("Set GIT_AUTHOR_NAME and GIT_AUTHOR_EMAIL");
        std::cout << minigit::commit(minigit::Repository::open(root), argv[3],
                                     name, email)
                  << '\n';
        return 0;
      }
    }
    if (argc < 3 || argc > 4 ||
        !(std::string_view(argv[1]) == "ls-tree" ||
          std::string_view(argv[1]) == "log" ||
          (argc == 3 && (std::string_view(argv[1]) == "status" ||
                         std::string_view(argv[1]) == "diff")) ||
          (argc == 4 && std::string_view(argv[1]) == "show") ||
          (argc == 3 && std::string_view(argv[1]) == "ls-files"))) {
      std::cerr << "Usage: minigit ls-tree REPO [DIRECTORY] | minigit ls-files "
                   "REPO | minigit show REPO FILE\n"
                   "minigit status REPO | minigit log REPO [REF] | minigit "
                   "diff REPO\nListings emit NUL-delimited records.\n";
      std::cerr << "minigit init REPO [sha256|sha1] | minigit add REPO PATH... "
                   "| minigit commit REPO MESSAGE\nminigit init-bare REPO [BRANCH] | minigit branch REPO NAME\n";
      std::cerr << "minigit checkout|merge REPO NAME\n";
#ifdef MINIGIT_HTTP
      std::cerr << "minigit clone URL DEST [BRANCH] [--depth N] | minigit fetch REPO URL [BRANCH] [--unshallow] | minigit push REPO URL BRANCH [--auth]\n";
#endif
      return 2;
    }
#ifdef _WIN32
    if (_setmode(_fileno(stdout), _O_BINARY) == -1)
      throw minigit::Error("Cannot set binary output");
#endif
    const auto repo =
        minigit::Repository::open(std::filesystem::u8path(argv[2]));
    const std::string_view op(argv[1]);
    if (op == "status") {
      for (const auto &entry : minigit::worktree_status(repo))
        std::cout << entry.flags << '\t' << entry.path << '\0';
    } else if (op == "log") {
      for (const auto &entry :
           minigit::read_log(repo, argc == 4 ? argv[3] : "HEAD", 100))
        std::cout << entry.id << '\t' << entry.summary << '\0';
    } else if (op == "diff") {
      const auto patch = minigit::worktree_diff(repo);
      if (patch.truncated)
        throw minigit::Error("Diff exceeds output limits");
      std::cout << patch.text;
    } else if (op == "ls-tree") {
      list_tree(repo, argc == 4 ? argv[3] : "");
    } else if (std::string_view(argv[1]) == "show") {
      show_file(repo, argv[3]);
    } else {
      const auto index = minigit::read_index(repo);
      for (const auto &entry : index.entries) {
        print_mode(entry.mode);
        std::cout << entry.object_id << ' ' << entry.stage << '\t' << entry.path
                  << '\0';
      }
    }
    std::cout.flush();
    if (!std::cout)
      throw minigit::Error("Cannot write MiniGit output");
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "minigit: " << error.what() << '\n';
    return 1;
  }
}
