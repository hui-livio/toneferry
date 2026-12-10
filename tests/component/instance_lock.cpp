#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.InstanceLock;

namespace
{
namespace fs = std::filesystem;
using tone_ferry::core::domain::ErrorCode;
using tone_ferry::platform::arch::InstanceLock;

class PrivateTree
{
public:
    PrivateTree()
    {
        auto pattern{(fs::temp_directory_path() / "toneferry-lock-XXXXXX").string()};
        REQUIRE(::mkdtemp(pattern.data()) != nullptr);
        root_ = pattern;
    }

    ~PrivateTree()
    {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }

    PrivateTree(const PrivateTree&)            = delete;
    PrivateTree& operator=(const PrivateTree&) = delete;
    fs::path root_;
};

void require_exit(pid_t child, int expected)
{
    REQUIRE(child > 0);
    int   status{};
    pid_t waited{};
    do
    {
        waited = ::waitpid(child, &status, 0);
    }
    while (waited == -1 && errno == EINTR);
    REQUIRE(waited == child);
    REQUIRE(WIFEXITED(status));
    REQUIRE(WEXITSTATUS(status) == expected);
}
} /* namespace */

TEST_CASE("Instance lock creates private entries without changing the process umask", "[instance-lock]")
{
    PrivateTree tree;
    const auto  existing{tree.root_ / "existing"};
    REQUIRE(::mkdir(existing.c_str(), 0700) == 0);
    REQUIRE(::chmod(existing.c_str(), 0750) == 0);
    const auto first{existing / "missing"};
    const auto second{first / "nested"};
    const auto data{second / "toneferry"};
    const auto lock{data / "instance.lock"};
    const auto child{::fork()};
    if (child == 0)
    {
        ::umask(0777);
        auto held{InstanceLock::acquire(data)};
        ::_exit(held && ::umask(0777) == 0777 ? 0 : 1);
    }
    require_exit(child, 0);
    struct stat info{};
    REQUIRE(::lstat(existing.c_str(), &info) == 0);
    CHECK((info.st_mode & 07777) == 0750);
    for (const auto& directory : {first, second, data})
    {
        CAPTURE(directory);
        REQUIRE(::lstat(directory.c_str(), &info) == 0);
        CHECK(S_ISDIR(info.st_mode));
        CHECK((info.st_mode & 07777) == 0700);
        CHECK(info.st_uid == ::geteuid());
    }
    REQUIRE(::lstat(lock.c_str(), &info) == 0);
    CHECK(S_ISREG(info.st_mode));
    CHECK((info.st_mode & 07777) == 0600);
    CHECK(info.st_uid == ::geteuid());
    CHECK(info.st_nlink == 1);
}

TEST_CASE("Instance lock rejects unsafe entries without repairing them", "[instance-lock]")
{
    PrivateTree tree;
    const auto  data{tree.root_ / "toneferry"};
    const auto  lock{data / "instance.lock"};
    REQUIRE(::mkdir(data.c_str(), 0700) == 0);
    auto requested{data};
    SECTION("data directory symlink even with a trailing slash")
    {
        const auto link{tree.root_ / "alias"};
        fs::create_directory_symlink(data, link);
        requested = link / "";
    }
    SECTION("nonprivate directory")
    {
        fs::permissions(data, fs::perms::group_read, fs::perm_options::add);
    }
    SECTION("symlink to a private file")
    {
        const auto target{tree.root_ / "other"};
        std::ofstream{target} << "original";
        REQUIRE(::chmod(target.c_str(), 0600) == 0);
        fs::create_symlink(target, lock);
    }
    SECTION("more than one hard link")
    {
        std::ofstream{lock} << "original";
        REQUIRE(::chmod(lock.c_str(), 0600) == 0);
        fs::create_hard_link(lock, tree.root_ / "other");
    }
    SECTION("wrong file permissions")
    {
        std::ofstream{lock} << "original";
        REQUIRE(::chmod(lock.c_str(), 0644) == 0);
    }
    SECTION("fifo")
    {
        REQUIRE(::mkfifo(lock.c_str(), 0600) == 0);
    }
    const auto before{fs::symlink_status(lock)};
    const auto directoryMode{fs::status(data).permissions()};
    const auto denied{InstanceLock::acquire(requested)};
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code_ == ErrorCode::Forbidden);
    CHECK(fs::status(data).permissions() == directoryMode);
    CHECK(fs::symlink_status(lock).type() == before.type());
    CHECK(fs::symlink_status(lock).permissions() == before.permissions());
    if (fs::is_regular_file(lock))
    {
        std::string content;
        std::ifstream{lock} >> content;
        CHECK(content == "original");
    }
}

TEST_CASE("Instance lock requires an absolute data directory with a named leaf", "[instance-lock]")
{
    PrivateTree tree;
    auto        embeddedNull{(tree.root_ / "truncated").string()};
    embeddedNull.append(1, '\0').append("suffix");
    for (const auto& path :
         {fs::path{}, fs::path{"relative"}, fs::path{"/"}, tree.root_ / ".", tree.root_ / "..", fs::path{embeddedNull}})
    {
        const auto result{InstanceLock::acquire(path)};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == ErrorCode::InvalidArgument);
    }
    CHECK(fs::is_empty(tree.root_));
}

TEST_CASE("Instance lock contention is Busy and release preserves the inode", "[instance-lock]")
{
    PrivateTree tree;
    const auto  alias{tree.root_ / "xdg"};
    fs::create_directory_symlink(tree.root_, alias);
    const auto data{alias / "nested" / "toneferry"};
    const auto lock{data / "instance.lock"};

    struct stat before{};
    {
        const auto held{InstanceLock::acquire(data)};
        REQUIRE(held);
        REQUIRE(::stat(lock.c_str(), &before) == 0);
        const auto busy{InstanceLock::acquire(data)};
        REQUIRE_FALSE(busy);
        CHECK(busy.error().code_ == ErrorCode::Busy);
        const auto child{::fork()};
        if (child == 0)
        {
            const auto second{InstanceLock::acquire(data)};
            ::_exit(!second && second.error().code_ == ErrorCode::Busy ? 0 : 1);
        }
        require_exit(child, 0);
    }
    struct stat after{};
    REQUIRE(::stat(lock.c_str(), &after) == 0);
    CHECK(after.st_ino == before.st_ino);
    REQUIRE(InstanceLock::acquire(data));
}

TEST_CASE("Instance lock releases its descriptor on exec", "[instance-lock]")
{
    PrivateTree tree;
    const auto  data{tree.root_ / "toneferry"};
    const auto  lock{data / "instance.lock"};
    const auto  child{::fork()};
    if (child == 0)
    {
        const auto held{InstanceLock::acquire(data)};
        if (held)
        {
            ::execl("/usr/bin/flock", "flock", "-n", lock.c_str(), "/usr/bin/true", static_cast<char*>(nullptr));
        }
        ::_exit(127);
    }
    require_exit(child, 0);
}
