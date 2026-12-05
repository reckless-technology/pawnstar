/// @file uci_commands_test.cpp The UCI front end, driven in process through ProcessInput.
///
/// test/uci_test.sh drives the built engine as a GUI does; this suite drives the same command table
/// (input_handling.h) and Game (game.h) inside one process, where it can read every line the engine writes and
/// reach the paths a short GUI session never takes: every `setoption`, every form of `position`, `go` with each
/// of its parameters (depth, nodes, movetime, the clock and increments for either side, movestogo, infinite,
/// ponder with ponderhit and stop, searchmoves, malformed values), every command that stops a search sent the
/// instant after `go` (the lost-stop race), the diagnostic commands (eval, nnue, getboard, bookmoves,
/// freebook, dbg, dbgclear, help, license, bench), malformed and unknown input, the root search's short cuts (a book
/// move, a forced move, no legal move) and the net loader's refusals (a missing file, an unstamped one, a
/// different architecture, a truncated one).
///
/// std::cout is swapped for a locked string buffer while a command runs, so the search thread's `info` and
/// `bestmove` lines are captured too; a search is always joined (StopThinking) before the buffer is read for the
/// last time and std::cout is given back, so no thread writes to it afterwards. The checks only assert what the
/// protocol promises (a bestmove, a legal one, from the restricted list, ...), never a particular search result,
/// so the suite is independent of the net's choices and of the machine's speed.
///
/// Usage:  test_uci_commands <net.bin>   (run from the repository root, where pawnstar.book is)
///   With no argument the suite is skipped, as the other net-dependent suites are.

#include "crc64.h"
#include "game.h"
#include "input_handling.h"
#include "nnue.h"
#include "test_report.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using namespace std::chrono_literals;

/// @brief A stream buffer that appends everything written to it to a string under a mutex, so the test thread can
/// read what the search thread has written so far while it is still writing.
class LockedStringBuffer : public std::streambuf
{
  public:
    /// @brief Everything written so far.
    std::string Text() const
    {
        std::lock_guard lock{mutex_};
        return text_;
    }

  protected:
    int_type overflow(int_type character) override
    {
        if (!traits_type::eq_int_type(character, traits_type::eof()))
        {
            std::lock_guard lock{mutex_};
            text_.push_back(traits_type::to_char_type(character));
        }
        return traits_type::not_eof(character);
    }

    std::streamsize xsputn(const char *characters, std::streamsize count) override
    {
        std::lock_guard lock{mutex_};
        text_.append(characters, static_cast<std::size_t>(count));
        return count;
    }

  private:
    mutable std::mutex mutex_; ///< Guards text_.
    std::string        text_;  ///< The captured output.
};

/// @brief While alive, std::cout writes into a LockedStringBuffer; the destructor gives std::cout its own buffer back.
class CapturedOutput
{
  public:
    CapturedOutput() : saved_{std::cout.rdbuf(&buffer_)}
    {
    }

    ~CapturedOutput()
    {
        std::cout.rdbuf(saved_);
    }

    CapturedOutput(const CapturedOutput &)            = delete;
    CapturedOutput &operator=(const CapturedOutput &) = delete;

    /// @brief Everything written to std::cout since construction.
    std::string Text() const
    {
        return buffer_.Text();
    }

    /// @brief Wait until the captured text contains @p needle, or @p timeout passes.
    /// @return Whether the text appeared.
    bool WaitFor(std::string_view needle, std::chrono::milliseconds timeout) const
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (Text().find(needle) == std::string::npos)
        {
            if (std::chrono::steady_clock::now() > deadline)
            {
                return false;
            }
            std::this_thread::sleep_for(2ms);
        }
        return true;
    }

  private:
    LockedStringBuffer buffer_; ///< Where std::cout writes while captured.
    std::streambuf    *saved_;  ///< std::cout's own buffer, restored on destruction.
};

/// @brief Generous ceiling for a search the test waits on: instrumented and sanitized builds run several times
/// slower than a release build, and a loaded CI runner slower again.
constexpr std::chrono::milliseconds kSearchTimeout = 120s;

bool Contains(std::string_view text, std::string_view needle)
{
    return text.find(needle) != std::string_view::npos;
}

/// @brief The lines of @p text that start with @p prefix.
std::vector<std::string> LinesStartingWith(const std::string &text, std::string_view prefix)
{
    std::vector<std::string> lines;
    std::istringstream       stream{text};
    for (std::string line; std::getline(stream, line);)
    {
        if (line.starts_with(prefix))
        {
            lines.push_back(line);
        }
    }
    return lines;
}

/// @brief The move a `bestmove <move> [ponder <move>]` line names, or empty if @p text holds no bestmove.
std::string BestMove(const std::string &text)
{
    const auto lines = LinesStartingWith(text, "bestmove ");
    if (lines.empty())
    {
        return {};
    }
    std::istringstream stream{lines.back()};
    std::string        keyword, move;
    stream >> keyword >> move;
    return move;
}

/// @brief Whether @p move (UCI notation) was legal in the position the search started from and is the move the game
/// went on to: the search thread plays its bestmove into the game before it prints it.
bool IsLegal(Game &game, const std::string &move)
{
    if (game.positions_.size() < 2)
    {
        return false;
    }
    const Position &searched = game.positions_[game.positions_.size() - 2];
    for (const Move &candidate : searched.GenerateLegalMoves())
    {
        if (candidate.ToString() == move)
        {
            return searched.MakeMove(candidate).hash_ == game.CurrentPosition().hash_;
        }
    }
    return false;
}

/// @brief Run synchronous commands and return what they wrote.
std::string Run(Game &game, std::initializer_list<std::string_view> lines)
{
    CapturedOutput output;
    for (std::string_view line : lines)
    {
        ProcessInput(game, line);
    }
    return output.Text();
}

/// @brief Send a `go` line, wait for its bestmove, join the search and return everything it wrote.
/// @param is_complete Set to whether a bestmove arrived before the timeout.
std::string SearchToBestMove(Game &game, std::string_view go_line, bool &is_complete)
{
    CapturedOutput output;
    ProcessInput(game, go_line);
    is_complete = output.WaitFor("bestmove", kSearchTimeout);
    game.StopThinking();
    return output.Text();
}

/// @brief Send a `go` line, let the search run for @p run_time, send @p resolving_line (stop or ponderhit), wait for
/// the bestmove, join the search and return everything written.
std::string SearchThenSend(Game &game, std::string_view go_line, std::chrono::milliseconds run_time,
                           std::string_view resolving_line, bool &is_complete)
{
    CapturedOutput output;
    ProcessInput(game, go_line);
    std::this_thread::sleep_for(run_time);
    ProcessInput(game, resolving_line);
    is_complete = output.WaitFor("bestmove", kSearchTimeout);
    game.StopThinking();
    return output.Text();
}

/// @brief Set or (with an empty value) remove an environment variable for this process.
void SetEnvironment(const char *name, const char *value)
{
#if defined(_WIN32)
    _putenv_s(name, value); // an empty value removes it
#else
    if (value[0] == '\0')
    {
        unsetenv(name);
    }
    else
    {
        setenv(name, value, 1);
    }
#endif
}

/// @brief Write @p bytes to a file in the temporary directory and return its path.
std::string WriteTempFile(const std::string &name, const std::string &bytes)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
    std::ofstream               out{path, std::ios::binary};
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return path.string();
}

std::string ReadFile(const std::string &path)
{
    std::ifstream in{path, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

void Check(bool condition, const std::string &message)
{
    test_report::Check(condition, message);
}

/// @brief Check, and on a failure print what the engine wrote, for the log.
void Check(bool condition, const std::string &message, const std::string &engine_output)
{
    if (!test_report::Check(condition, message))
    {
        std::cout << "  engine output was:\n" << engine_output << "  (end of engine output)\n";
    }
}

// ---- The scenarios -------------------------------------------------------------------------------------------

void HandshakesAndDiagnostics(Game &game)
{
    const std::string uci = Run(game, {"uci"});
    Check(Contains(uci, "id name Pawnstar ") && Contains(uci, "id author ") && uci.ends_with("uciok\n"),
          "uci: identifies the engine and ends with uciok");
    for (const char *option : {"Hash", "Threads", "Ponder", "EvalFile", "Clear Hash", "Move Overhead", "OwnBook"})
    {
        Check(Contains(uci, std::format("option name {} type", option)), std::format("uci: advertises {}", option));
    }
    // The Hash DEFAULT is pinned to the exact number, which the loop above cannot see. pawnstar, pawnstar-rs and
    // pawnstar-go are bit-exact with each other at a fixed depth only while their transposition tables are the same
    // size - table size changes the collision pattern and so the node count - and `bench` pins 64 MB in all three,
    // so the one cross-port gate there was could not see a default that had drifted. pawnstar-go's did, to 512, and
    // every UCI `go` the three answered diverged for months (diagnosed 2026-10-27). Changing this number means
    // changing it in all three ports together; claude-skills' reckless-nnue/scripts/hash-default-parity.sh compares
    // the three binaries.
    Check(Contains(uci, std::format("option name Hash type spin default {} min 1 max 4096\n", kHashtableMegabytes)) &&
              kHashtableMegabytes == 64,
          "uci: advertises Hash default 64, the value the Rust and Go ports advertise too", uci);
    Check(Run(game, {"isready"}) == "readyok\n", "isready: readyok");
    Check(Run(game, {"", "   ", "xyzzy plugh", "Go depth 1"}).empty(),
          "blank lines, unknown and wrongly-cased commands are ignored silently");

    const std::string help                = Run(game, {"help"});
    bool              lists_every_command = Contains(help, "Available commands:");
    for (const Handler &handler : handlers)
    {
        lists_every_command = lists_every_command && Contains(help, handler.name_);
    }
    Check(lists_every_command, "help: lists every command in the table");

    // The notice the shipped network's training data obliges has to reach a user who downloaded only a binary,
    // so the engine prints it itself. These are the facts ODbL asks the notice to name, and both runs by name:
    // the attribution line is per run, and a notice that named one of them would be incomplete.
    const std::string license = Run(game, {"license"});
    Check(Contains(license, "GNU General Public License, version 3 only") && !Contains(license, "or later") &&
              Contains(license, "Leela Chess Zero self-play training data") && Contains(license, "run test91") &&
              Contains(license, "run test60") && Contains(license, "http://opendatacommons.org/licenses/odbl/1.0/") &&
              Contains(license, "http://opendatacommons.org/licenses/dbcl/1.0/") && Contains(license, "Produced Work"),
          "license: names the engine's license and the training data's, both runs and both ODbL URLs", license);
    // The two notices this repository owes that the Rust port does not: the bullet-adapted trainer sources are
    // here, so the MIT notice is owed here. The rest of the text is that port's, line for line.
    Check(Contains(license, "tools/bullet/") && Contains(license, "MIT-licensed") &&
              Contains(license, "THIRD-PARTY-NOTICES.md") && Contains(license, "PlentyChess") &&
              Contains(license, "Yoshie2000"),
          "license: names bullet's MIT notice and the withdrawn training data", license);
    // The opening book's provenance, which is the one claim in this notice that used to be WRONG: the book was
    // derived from TSCP's book.txt and called public domain, and TSCP is Copyright 1997 Tom Kerrigan under an
    // informal non-commercial permission - GPL-incompatible, and not a dedication at all. The book is now
    // built from the Lichess open database, whose CC0 dedication makes the claim true. Two things are pinned
    // here and both matter: that the new source and its dedication are named, and that the old claim is GONE.
    // A notice that still said "TSCP" would be the exact defect this replaced.
    Check(Contains(license, "Lichess open database") && Contains(license, "https://database.lichess.org/") &&
              Contains(license, "CC0 1.0") && Contains(license, "https://creativecommons.org/publicdomain/zero/1.0/") &&
              !Contains(license, "TSCP") && !Contains(license, "Kerrigan"),
          "license: names the book's Lichess CC0 source, and no longer claims TSCP", license);
    // CC0 asks for no attribution at all, so the notice must not imply that Pawnstar owes one: overstating an
    // obligation is its own kind of false provenance claim, and this check is what stops a later edit quietly
    // turning the courtesy back into a duty.
    Check(Contains(license, "CC0 waives attribution"),
          "license: says plainly that the Lichess credit is owed to nobody", license);
    // Not every line of the book came from the database: screening marks the moves this engine rates far below its
    // own choice, and where that left a position nothing it would play, its own choice was added there. Those lines
    // are this project's work. The notice says so because a reader checking the book's provenance against the CC0
    // paragraph should not have to discover the distinction from the book file itself.
    Check(Contains(license, "Eighty-four of the book's 3,328 lines"),
          "license: distinguishes the lines the engine chose from the database's own", license);

    const std::string dbg = Run(game, {"dbgclear", "dbg"});
#if DEBUGX
    Check(Contains(dbg, "DEBUGX") && Contains(dbg, "*****"), "dbgclear + dbg: prints the counter banner");
#else
    Check(dbg.empty(), "dbgclear + dbg: silent with the DEBUGX counters compiled out");
#endif

    const std::string eval = Run(game, {"position startpos", "eval", "nnue"});
    Check(Contains(eval, "evaluation ") && Contains(eval, "(nnue)"), "eval: prints the static evaluation");
    Check(Contains(eval, "\nnnue ") || eval.starts_with("nnue "), "nnue: prints the raw network evaluation");
}

void Positions(Game &game)
{
    constexpr std::string_view kStart = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";
    Check(Run(game, {"position startpos", "getboard"}) == std::format("{}\n", kStart),
          "position startpos + getboard: the start position's FEN");

    Check(Run(game, {"position startpos moves e2e4 e7e5 g1f3", "getboard"}) ==
              "rnbqkbnr/pppp1ppp/8/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R b KQkq - 1 2\n",
          "position startpos moves ...: the moves are played in order");

    // FENs round-trip through getboard: castling subsets and none, an en-passant square, the clocks.
    for (const char *fen :
         {"r3k2r/8/8/8/8/8/8/R3K2R w Kq - 7 31", "4k3/8/8/8/8/8/8/4K3 b - - 0 60",
          "rnbqkbnr/ppp1pppp/8/8/3pP3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 3", "r3k2r/8/8/8/8/8/8/R3K2R b Qk - 0 1"})
    {
        Check(Run(game, {std::format("position fen {}", fen), "getboard"}) == std::format("{}\n", fen),
              std::format("position fen + getboard round trip: {}", fen));
    }

    Check(Run(game, {"position fen 4k3/8/8/8/8/8/8/R3K3 w Q - 0 1 moves e1c1", "getboard"}) ==
              "4k3/8/8/8/8/8/8/2KR4 b - - 1 1\n",
          "position fen <six fields> moves ...: castles queenside");
    Check(Run(game, {"position fen 4k3/8/8/8/8/8/8/4K2R w K moves e1g1", "getboard"}) ==
              "4k3/8/8/8/8/8/8/5RK1 b - - 1 1\n",
          "position fen <three fields> moves ...: a short FEN ended by the moves keyword");
    Check(Run(game, {"position fen 4k3/8/8/8/8/8/8/4K2R w K", "getboard"}) == "4k3/8/8/8/8/8/8/4K2R w K - 0 1\n",
          "position fen <three fields>: a short FEN at the end of the line is still applied");
    Check(Run(game, {"position fen 4k3/P7/8/8/8/8/8/4K3 w - - 0 1 moves a7a8q", "getboard"}) ==
              "Q3k3/8/8/8/8/8/8/4K3 b - - 0 1\n",
          "position ... moves a7a8q: a promotion is played by its suffixed name");

    Run(game, {"position startpos moves e2e4"});
    Check(Run(game, {"position moves e7e5", "getboard"}) ==
              "rnbqkbnr/pppp1ppp/8/4p3/4P3/8/PPPP1PPP/RNBQKBNR w KQkq e6 0 2\n",
          "position moves ... with no source: the moves are applied to the current position");
    Check(Run(game, {"position startpos moves e2e5 e2e4", "getboard"}) ==
              "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1\n",
          "position ... moves: an illegal move is skipped and the rest are played");
    Check(Run(game, {"position fen garbage", "getboard"}) == std::format("{}\n", kStart),
          "position fen <garbage>: falls back to the start position");
    Check(Run(game, {"position fen 8/8/8/8/8/8/8/8 w - - 0 1", "getboard"}) == std::format("{}\n", kStart),
          "position fen <no kings>: falls back to the start position");
    // A right the board cannot support is dropped rather than carried into the search (issue #30): this FEN
    // out of Leela's test80 archive is a Chess960 game read as standard chess, so it claims KQ while
    // White's rooks stand on c1 and g1. Carried, the search generated e1c1 once c1 emptied and MakeMove
    // moved a rook from an empty a1, which killed the engine on untrusted `position fen` input.
    Check(Run(game, {"position fen b2rk3/p2p1nr1/1p2n1p1/1Np2p1p/2P2P1P/1P1BP1P1/P4N2/2R1K1R1 w KQ - 1 16",
                     "getboard"}) == "b2rk3/p2p1nr1/1p2n1p1/1Np2p1p/2P2P1P/1P1BP1P1/P4N2/2R1K1R1 w - - 1 16\n",
          "position fen <castling rights the board cannot support>: the rights are dropped");
    Run(game, {"position fen 4k3/8/8/8/8/8/8/4K3 w - - 0 1"});
    Check(Run(game, {"position nonsense", "getboard"}) == "4k3/8/8/8/8/8/8/4K3 w - - 0 1\n",
          "position <unknown source>: leaves the position alone");

    // Game's own move stack: a null move and its undo leave the position as it was.
    Run(game, {"position startpos"});
    const std::size_t depth_before = game.positions_.size();
    game.MakeNullMove();
    Check(game.positions_.size() == depth_before + 1 && game.CurrentPosition().color_to_move_ == kBlack,
          "Game::MakeNullMove passes the move to the other side");
    game.UndoMove();
    const Game &const_game = game;
    Check(game.positions_.size() == depth_before && const_game.CurrentPosition().ToString() == kStart,
          "Game::UndoMove restores the previous position");
    Check(game.PlayMove(std::string_view{"e2e5"}) == Move::None(), "Game::PlayMove(\"e2e5\") refuses an illegal move");
}

/// @brief The fifty-move clock (FIDE 9.3, FEN's halfmove clock) counts plies since the last pawn move or capture,
/// so castling - neither - counts like any other piece move and never resets it.
void FiftyMoveClock(Game &game)
{
    struct Case
    {
        const char *position_; ///< The `position` command's argument.
        const char *fen_;      ///< What getboard must print after it.
        const char *what_;     ///< The case, for the report.
    };

    constexpr Case kCases[] = {
        {"fen r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 12 40 moves e1g1", "r3k2r/8/8/8/8/8/8/R4RK1 b kq - 13 40",
         "white castles kingside"},
        {"fen r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 12 40 moves e1c1", "r3k2r/8/8/8/8/8/8/2KR3R b kq - 13 40",
         "white castles queenside"},
        {"fen r3k2r/8/8/8/8/8/8/R3K2R b KQkq - 12 40 moves e8g8", "r4rk1/8/8/8/8/8/8/R3K2R w KQ - 13 41",
         "black castles kingside"},
        {"fen r3k2r/8/8/8/8/8/8/R3K2R b KQkq - 12 40 moves e8c8", "2kr3r/8/8/8/8/8/8/R3K2R w KQ - 13 41",
         "black castles queenside"},
        {"fen r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 12 40 moves e1g1 e8c8 a1a2", "2kr3r/8/8/8/8/8/R7/5RK1 b - - 15 41",
         "both castle, then a rook move: the clock runs on"},
        {"fen r3k2r/p7/8/8/8/8/8/R3K2R w KQkq - 12 40 moves e1g1 a7a6", "r3k2r/8/p7/8/8/8/8/R4RK1 w kq - 0 41",
         "a pawn move after castling resets the clock"},
        {"fen r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 12 40 moves e1g1 a8a1", "4k2r/8/8/8/8/8/8/r4RK1 w k - 0 41",
         "a capture after castling resets the clock"},
    };
    for (const Case &c : kCases)
    {
        const std::string board = Run(game, {std::format("position {}", c.position_), "getboard"});
        Check(board == std::format("{}\n", c.fen_), std::format("fifty-move clock: {}", c.what_), board);
        // The FEN after castling reads back as itself.
        Check(Run(game, {std::format("position fen {}", c.fen_), "getboard"}) == board,
              std::format("fifty-move clock: the FEN after '{}' round-trips", c.what_));
    }

    // At 99 plies with no pawn to move and nothing to capture, every move - castling included - reaches the
    // hundredth ply and draws, so two rooks up is scored as a draw.
    bool is_complete = false;
    Run(game, {"position fen 4k3/8/8/8/8/8/8/R3K2R w KQ - 99 80"});
    std::string out = SearchToBestMove(game, "go depth 4", is_complete);
    Check(is_complete && Contains(out, "score cp    0"),
          "fifty-move clock at 99: every move draws, castling too, so the score is 0", out);
    // Castling as the hundredth ply draws the position it reaches.
    out = Run(game, {"position fen 4k3/8/8/8/8/8/8/R3K2R w KQ - 99 80 moves e1g1", "getboard", "eval"});
    Check(Contains(out, "4k3/8/8/8/8/8/8/R4RK1 b - - 100 80\n") && Contains(out, "evaluation 0 (nnue)"),
          "fifty-move clock: castling on the 100th ply draws the position it reaches", out);

    // Checkmate takes precedence over the fifty-move draw (FIDE 5.1.1): at 99 plies Ra8 is the hundredth and
    // mates, so it is scored as mate in one and played, where every other move draws.
    Run(game, {"position fen 6k1/5ppp/8/8/8/8/8/R5K1 w - - 99 80"});
    out = SearchToBestMove(game, "go depth 4", is_complete);
    Check(is_complete && Contains(out, "score mate  1") && Contains(out, "bestmove a1a8"),
          "fifty-move clock: a mate on the 100th ply is mate, not a draw, and is played", out);
    // The reverse: at 100 plies the clock still draws a position in check with a move to make (with the f7 pawn
    // gone, Ra8+ leaves the king f7) and one not in check (Ra2, the one move searched).
    Run(game, {"position fen 6k1/6pp/8/8/8/8/8/R5K1 w - - 99 80"});
    out = SearchToBestMove(game, "go depth 4", is_complete);
    Check(is_complete && Contains(out, "score cp    0"),
          "fifty-move clock: a check on the 100th ply that leaves a legal move draws", out);
    Run(game, {"position fen 6k1/5ppp/8/8/8/8/8/R5K1 w - - 99 80"});
    out = SearchToBestMove(game, "go depth 4 searchmoves a1a2", is_complete);
    Check(is_complete && Contains(out, "score cp    0") && Contains(out, "bestmove a1a2"),
          "fifty-move clock: a quiet move on the 100th ply draws, though another mates", out);
}

void Options(Game &game)
{
    Run(game, {"setoption name Threads value 3"});
    Check(game.thread_count_ == 3, "setoption Threads 3");
    Run(game, {"setoption name Threads value 0"});
    Check(game.thread_count_ == 1, "setoption Threads 0 clamps to 1");
    Run(game, {"setoption name Threads value 100000"});
    Check(game.thread_count_ == kMaxSearchThreads, "setoption Threads 100000 clamps to the maximum");
    Run(game, {"setoption name Threads value 1"});

    Run(game, {"setoption name Move Overhead value 120"});
    Check(game.move_overhead_ == ChessClock::Duration{120}, "setoption Move Overhead 120 (a two-word name)");
    Run(game, {"setoption name Move Overhead value 99999"});
    Check(game.move_overhead_ == ChessClock::Duration{5000}, "setoption Move Overhead clamps to 5000");
    Run(game, {"setoption name Move Overhead value 30"});

    Run(game, {"setoption name OwnBook value false"});
    Check(!game.use_own_book_, "setoption OwnBook false");
    Run(game, {"setoption name OwnBook value true"});
    Check(game.use_own_book_, "setoption OwnBook true");

    Run(game, {"setoption name Hash value 0"});
    Check(game.transposition_table_.UsageStats().first == 0, "setoption Hash 0 clamps to 1 MB, empty");
    Run(game, {"setoption name Hash value 16"});
    // Put something in the table, then press the Clear Hash button.
    Run(game, {"setoption name OwnBook value false", "position startpos"});
    bool is_complete = false;
    SearchToBestMove(game, "go depth 4", is_complete);
    const std::size_t filled = game.transposition_table_.UsageStats().first;
    Run(game, {"setoption name Clear Hash"});
    Check(filled > 0 && game.transposition_table_.UsageStats().first == 0,
          "setoption Clear Hash empties a filled transposition table");

    const int threads_before = game.thread_count_;
    Run(game, {"setoption name NoSuchOption value 7", "setoption", "setoption value 3 name", "setoption Threads 5"});
    Check(game.thread_count_ == threads_before, "setoption: unknown names and malformed lines change nothing");
}

void NetLoading(Game &game, const std::string &net_path)
{
    // The no-net diagnostics, on a Game that never loaded one. They used to be reached by refusing a net
    // on the loaded Game, which only worked because a refusal cleared `loaded_` — the very behavior that
    // left the engine answering readyok with weight arrays Load had never filled. A fresh Game reaches the
    // same two lines without asking a refusal to break anything.
    {
        auto  bare_ptr = std::make_unique<Game>();
        Game &bare     = *bare_ptr;
        Check(!bare.nnue_network_.loaded_, "a Game that has loaded no net reports none loaded");
        Check(bare.nnue_network_.loaded_net_origin_.empty(),
              "a Game that has loaded no net names no net as its origin");
        const std::string without_net = Run(bare, {"position startpos", "eval", "nnue"});
        Check(Contains(without_net, "info string no NNUE net loaded"), "eval without a net: says so");
        Check(Contains(without_net, "info string NNUE: no net loaded"), "nnue without a net: says so");

        // A refusal on a Game that never loaded a net has nothing to keep, and must not claim it kept
        // something. Unreachable through the engine binary (main exits rather than start with no net), so
        // this is where it is reached from.
        const std::string nothing_kept = Run(bare, {"setoption name EvalFile value this/file/does/not/exist.bin"});
        Check(Contains(nothing_kept, "info string NNUE: no net was loaded, and "
                                     "'this/file/does/not/exist.bin' was refused, so there is still no net in play"),
              "setoption EvalFile on a Game with no net: says there is still no net in play");
        Check(!Contains(nothing_kept, "keeping the net already loaded"),
              "setoption EvalFile on a Game with no net: claims to keep nothing");
    }

    // **A refused net changes nothing.** Not "leaves no net loaded" — that was the trap. Every check the
    // loader makes happens before a weight is written, so the net that was playing is still playing, and
    // the engine stays in a state it has defined behavior for.
    const int         evaluation_before = game.nnue_network_.Evaluate(game.CurrentPosition());
    const std::string origin_before     = game.nnue_network_.loaded_net_origin_;
    Check(!origin_before.empty(), "a loaded net names where it came from");
    const std::string missing_out = Run(game, {"setoption name EvalFile value this/file/does/not/exist.bin"});
    Check(game.nnue_network_.loaded_, "setoption EvalFile <missing file>: refused, the loaded net is untouched");
    Check(game.nnue_network_.Evaluate(game.CurrentPosition()) == evaluation_before,
          "setoption EvalFile <missing file>: refused, and the net still evaluates as it did");
    // **The half that was missing: which net is playing now.** The loader said why it refused the file; only
    // this line says what the engine went on using, and without it a harness sets EvalFile, sees readyok and
    // credits a thousand games to a net that never played a move.
    Check(Contains(missing_out, std::format("info string NNUE: keeping the net already loaded ('{}'); "
                                            "'this/file/does/not/exist.bin' was refused and is not in play",
                                            origin_before)),
          "setoption EvalFile <missing file>: names the net that is still playing");
    Check(game.nnue_network_.loaded_net_origin_ == origin_before,
          "setoption EvalFile <missing file>: the loaded net's origin is unchanged");

    const std::string net_bytes = ReadFile(net_path);
    auto              scratch   = std::make_unique<nnue::Network>(); // megabytes of weights: never on the stack
    Check(scratch->LoadFromMemory(reinterpret_cast<const std::uint8_t *>(net_bytes.data()), net_bytes.size(), "copy"),
          "Network::LoadFromMemory accepts the shipped net's bytes");

    const std::string unstamped = WriteTempFile("pawnstar_uci_unstamped.bin", "not a net, just some bytes here....");
    Run(game, {std::format("setoption name EvalFile value {}", unstamped)});
    Check(game.nnue_network_.loaded_, "setoption EvalFile <unstamped file>: refused, the loaded net is untouched");

    // The eval cache belongs to the net that is playing, so a refusal must leave it alone: clearing it would
    // throw away warm evaluations for a net change that never happened. A sentinel entry is the cheapest way
    // to see it either survive a refusal or go when the net really does change.
    constexpr zobrist_t kSentinelHash  = 0xFEEDFACECAFEB000ULL;
    constexpr int       kSentinelScore = 1234;
    int                 cached         = 0;
    game.eval_cache_.Store(kSentinelHash, kSentinelScore);
    Check(game.eval_cache_.Probe(kSentinelHash, cached) && cached == kSentinelScore,
          "the eval cache holds what was stored in it");

    // Every way an RNNUE1 net can be wrong, each built from the shipped net so nothing but the one fault
    // differs. A refused net must leave no net loaded: the trap this closes is an engine that quietly falls
    // back to another net and plays on, reporting a plausible Elo for a net that never played a move.
    const auto re_crc_header = [](std::string &image) {
        // Rewrite header_crc over the first 56 bytes, so a field change is caught as a field change rather
        // than as a corrupt header (the CRC is checked first, by design).
        nnue::NetHeader header{};
        std::memcpy(&header, image.data(), sizeof(header));
        header.header_crc_ =
            crc64::Checksum(reinterpret_cast<const std::uint8_t *>(image.data()), nnue::kNetHeaderCrcBytes);
        std::memcpy(image.data(), &header, sizeof(header));
    };
    const auto with_header_field = [&]<typename Field>(Field nnue::NetHeader::*field, Field value) {
        std::string     image = net_bytes;
        nnue::NetHeader header{};
        std::memcpy(&header, image.data(), sizeof(header));
        header.*field = value;
        std::memcpy(image.data(), &header, sizeof(header));
        re_crc_header(image);
        return image;
    };

    std::string wrong_magic    = net_bytes;
    wrong_magic[2]             = 'X';
    std::string psn1_container = net_bytes;
    std::memcpy(psn1_container.data(), "PSN1", 4);
    std::string corrupt_header = net_bytes;
    corrupt_header[14] ^= 0x01; // king_buckets, with header_crc deliberately left stale
    std::string corrupt_payload = net_bytes;
    corrupt_payload[sizeof(nnue::NetHeader) + 777] ^= 0x01;
    std::string appended_to = net_bytes + std::string(64, 'x');
    // reserved_[0] non-zero, header_crc recomputed: a reader of this version must refuse a net that has
    // already spent the bytes a later version would extend the header with.
    std::string reserved_used = net_bytes;
    reserved_used[28]         = 0x01;
    re_crc_header(reserved_used);

    const std::pair<std::string, std::string> bad_nets[] = {
        {"pawnstar_uci_wrong_magic.bin", wrong_magic},
        {"pawnstar_uci_psn1.bin", psn1_container},
        {"pawnstar_uci_corrupt_header.bin", corrupt_header},
        {"pawnstar_uci_corrupt_payload.bin", corrupt_payload},
        {"pawnstar_uci_truncated.bin", net_bytes.substr(0, 4096)},
        {"pawnstar_uci_appended.bin", appended_to},
        {"pawnstar_uci_short.bin", net_bytes.substr(0, 16)},
        {"pawnstar_uci_king_buckets.bin",
         with_header_field(&nnue::NetHeader::king_buckets_, static_cast<std::uint16_t>(nnue::kNumKingBuckets + 1))},
        {"pawnstar_uci_hidden_size.bin",
         with_header_field(&nnue::NetHeader::hidden_size_, static_cast<std::uint16_t>(512))},
        {"pawnstar_uci_output_buckets.bin",
         with_header_field(&nnue::NetHeader::output_buckets_, static_cast<std::uint16_t>(nnue::kNumOutputBuckets + 1))},
        {"pawnstar_uci_mirroring.bin",
         with_header_field(&nnue::NetHeader::flags_,
                           static_cast<std::uint8_t>(net_bytes[20] ^ nnue::kNetFlagKingMirroring))},
        // The OTHER format version, derived from this build's rather than written down: 1 is v12's shape
        // (mirroring off, one output head) and 2 is the shared one (mirroring on with eight), so a literal
        // 2 here is "a version this engine does not speak" only while this engine speaks 1. At the shared
        // shape it named the build's own version, the engine accepted the net exactly as it should, and the
        // check failed for being wrong rather than the engine being wrong. Deriving it is the same rule the
        // container itself follows — the version comes from the shape, never from a literal.
        {"pawnstar_uci_format_version.bin",
         with_header_field(&nnue::NetHeader::format_version_,
                           static_cast<std::uint16_t>(nnue::kNetFormatVersion == 1 ? 2 : 1))},
        {"pawnstar_uci_map_crc.bin",
         with_header_field(&nnue::NetHeader::king_bucket_map_crc_, static_cast<std::uint64_t>(1))},
        {"pawnstar_uci_payload_bytes.bin",
         with_header_field(&nnue::NetHeader::payload_bytes_, static_cast<std::uint64_t>(nnue::kNetPayloadBytes + 2))},
        {"pawnstar_uci_payload_crc.bin",
         with_header_field(&nnue::NetHeader::payload_crc_, static_cast<std::uint64_t>(0))},
        {"pawnstar_uci_reserved.bin", reserved_used},
    };
    std::vector<std::string> written;
    for (const auto &[name, image] : bad_nets)
    {
        const std::string path = WriteTempFile(name, image);
        written.push_back(path);
        const std::string output = Run(game, {std::format("setoption name EvalFile value {}", path)});
        Check(Contains(output, "info string NNUE: refusing net"),
              std::format("setoption EvalFile <{}>: says on stdout that it refused it", name));
        Check(game.nnue_network_.loaded_ && game.nnue_network_.Evaluate(game.CurrentPosition()) == evaluation_before,
              std::format("setoption EvalFile <{}>: refused, and the loaded net is untouched", name));
        Check(Contains(output, std::format("info string NNUE: keeping the net already loaded ('{}'); '{}' was "
                                           "refused and is not in play",
                                           origin_before, path)),
              std::format("setoption EvalFile <{}>: names the net that is still playing", name));
        Check(game.nnue_network_.loaded_net_origin_ == origin_before,
              std::format("setoption EvalFile <{}>: the loaded net's origin is unchanged", name));
        Check(game.eval_cache_.Probe(kSentinelHash, cached) && cached == kSentinelScore,
              std::format("setoption EvalFile <{}>: refused, so the eval cache of the net still playing is "
                          "kept",
                          name));
    }

    const std::string loaded_out = Run(game, {std::format("setoption name EvalFile value {}", net_path)});
    Check(game.nnue_network_.loaded_, "setoption EvalFile <the shipped net>: loaded again");
    // The success is a protocol message like the refusal is: `info string` on stdout, where a GUI reads it. It
    // went to stderr alone, with the prefix on it, and no GUI ever saw which net was playing.
    Check(Contains(loaded_out, std::format("info string NNUE: loaded net '{}'\n", net_path)),
          "setoption EvalFile <the shipped net>: says on stdout, as an info string, which net it loaded");
    Check(game.nnue_network_.loaded_net_origin_ == net_path,
          "setoption EvalFile <the shipped net>: the loaded net's origin is the file it came from");
    Check(!game.eval_cache_.Probe(kSentinelHash, cached),
          "setoption EvalFile <a net that loads>: the eval cache of the previous net is cleared");
    Check(Contains(Run(game, {"eval"}), "evaluation "), "eval with the net reloaded");

    written.push_back(unstamped);
    for (const std::string &path : written)
    {
        std::remove(path.c_str());
    }
}

void Searches(Game &game)
{
    bool is_complete = false;
    Run(game, {"setoption name OwnBook value false", "setoption name Threads value 1", "ucinewgame"});

    std::string out = SearchToBestMove(game, "go depth 5", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)) && Contains(out, "info depth"),
          "go depth 5: info lines (iterations past the shallow depth 3), then a legal bestmove", out);

    // Each search plays its bestmove into the game, so every search below sets its position first.
    Run(game, {"position startpos"});
    out = SearchToBestMove(game, "go nodes 3000", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go nodes 3000: stops at the node budget with a bestmove", out);

    Run(game, {"position startpos"});
    out = SearchToBestMove(game, "go movetime 150", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go movetime 150: a bestmove within the fixed time", out);

    Run(game, {"position startpos"});
    out = SearchToBestMove(game, "go wtime 3000 btime 1000 winc 20 binc 0 movestogo 12", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go wtime/btime/winc/binc/movestogo (white to move)", out);

    Run(game, {"position startpos moves e2e4"});
    out = SearchToBestMove(game, "go wtime 1000 btime 4000 winc 0 binc 30", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go wtime/btime/winc/binc (black to move, sudden death)", out);

    Run(game, {"position startpos"});
    out = SearchThenSend(game, "go infinite", 0ms, "stop", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go infinite + stop at once: stop ends it with a bestmove", out);

    Run(game, {"position startpos"});
    out = SearchThenSend(game, "go ponder wtime 4000 btime 4000", 300ms, "ponderhit", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go ponder + ponderhit: the ponder search becomes timed", out);

    // A ponder search that finishes on its own must hold its bestmove until the GUI resolves the ponder.
    // Checked once the capture is gone, or its result line would be captured with the engine's output.
    {
        Run(game, {"position startpos"});
        bool is_held = false;
        {
            CapturedOutput output;
            ProcessInput(game, "go ponder depth 2");
            std::this_thread::sleep_for(500ms);
            is_held = !Contains(output.Text(), "bestmove");
            ProcessInput(game, "stop");
            is_complete = output.WaitFor("bestmove", kSearchTimeout);
            game.StopThinking();
            out = output.Text();
        }
        Check(is_held && is_complete, "go ponder depth 2: the finished search waits for stop before its bestmove", out);
    }

    Run(game, {"position startpos"});
    out = SearchToBestMove(game, "go searchmoves h2h3 a2a3 depth 4", is_complete);
    Check(is_complete && (BestMove(out) == "h2h3" || BestMove(out) == "a2a3"),
          "go searchmoves h2h3 a2a3 depth 4: the bestmove is from the list (a keyword ends it)", out);
    Run(game, {"position startpos"});
    out = SearchToBestMove(game, "go depth 3 searchmoves b1a3", is_complete);
    Check(is_complete && BestMove(out) == "b1a3", "go depth 3 searchmoves b1a3: a single searched move", out);
    Run(game, {"position startpos"});
    out = SearchToBestMove(game, "go searchmoves z9z9 depth 2", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go searchmoves <no legal move>: the list is ignored", out);
    Run(game, {"position startpos"});
    out = SearchToBestMove(game, "go depth 2 frobnicate 7", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go with an unknown token: the token is ignored", out);

    // Lazy SMP: helper threads alongside the main thread.
    Run(game, {"setoption name Threads value 3", "position startpos"});
    out = SearchToBestMove(game, "go depth 7", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "Threads 3, go depth 7: helpers run and the main thread answers",
          out);
    Run(game, {"setoption name Threads value 1"});

    // A game history behind the root (the search seeds its repetition stack from it).
    Run(game, {"position startpos moves g1f3 g8f6 f3g1 f6g8 g1f3"});
    out = SearchToBestMove(game, "go depth 4", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)), "go after a move history with a repetition", out);

    // The FEN of issue #30, searched on the table every search above has warmed, as it was first seen to die: it
    // claims KQ with White's rooks on c1 and g1, and once the search moved the c1 rook away the generator
    // emitted e1c1 and MakeMove moved a rook from an empty a1 - an access violation at depth 8 on Windows,
    // a SIGSEGV on Linux, three runs of three. It needs no warm table: alone from a fresh process, the published
    // 2.1.0 Windows binary died at go depth 8 in ten runs of ten, five with default threads and five with Threads 1
    // (a Windows laptop, 2026-11-06). The rights are dropped at the parse now, so what this asserts is the protocol's
    // own promise: the search finishes and answers with a legal move.
    Run(game, {"position fen b2rk3/p2p1nr1/1p2n1p1/1Np2p1p/2P2P1P/1P1BP1P1/P4N2/2R1K1R1 w KQ - 1 16"});
    out = SearchToBestMove(game, "go depth 8", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)),
          "go depth 8 on a FEN claiming castling rights the board cannot support (issue #30)", out);
}

/// @brief Under a hard limit a completed search decides the move even where the depth-3 ordering pass cannot finish.
/// From a cold table 2.3.0's depth-3 pass took 276,020 nodes on this FEN, so under any node limit up to that, and
/// at 8+0.08 with an 80 ms hard budget, it answered with no `info` line: no search had completed. A hard limit (a
/// deadline or a node limit) now runs a depth-1 pass first, 1,982 nodes here, which completes and reports itself.
/// With no limit the depth-3 pass runs alone, as before, so fixed-depth searches and the bench are unchanged.
void OrderingPassUnderAHardLimit(Game &game)
{
    bool is_complete = false;
    Run(game, {"setoption name OwnBook value false", "setoption name Threads value 1"});
    constexpr std::string_view kPosition = "position fen 3k3b/3P1KP1/8/5B2/7p/7P/1p6/8 b - - 0 92";
    for (const char *go_line : {"go nodes 4096", "go nodes 65536", "go wtime 664 btime 1110 winc 80 binc 80"})
    {
        Run(game, {"ucinewgame", kPosition});
        const std::string out = SearchToBestMove(game, go_line, is_complete);
        Check(is_complete && IsLegal(game, BestMove(out)) && Contains(out, "info depth  1 "),
              std::format("{}: the depth-1 pass completes and reports itself before the bestmove", go_line), out);
    }
    Run(game, {"ucinewgame", kPosition});
    const std::string out = SearchToBestMove(game, "go depth 3", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)) && !Contains(out, "info depth"),
          "go depth 3: no hard limit, so the depth-3 pass runs alone and prints nothing, as before", out);
}

/// @brief Every command that stops a search, sent the instant after `go` with no pause, ends it with a bestmove.
/// The root search once cleared the cancel flag as it began, so a `stop` (or `quit`, a new `go`, `ucinewgame`) that
/// reached StopThinking before the worker got that far was lost: the search ran on and StopThinking waited in join()
/// for ever. Every iteration here hung before the fix. A watchdog turns such a hang into a failure and an exit, since
/// the blocked join cannot be abandoned.
void StopRaces(Game &game)
{
    Run(game, {"setoption name OwnBook value false", "setoption name Threads value 1"});
    std::atomic<bool> is_finished{false};
    std::thread       watchdog{[&is_finished] {
        const auto deadline = std::chrono::steady_clock::now() + kSearchTimeout;
        while (!is_finished.load())
        {
            if (std::chrono::steady_clock::now() > deadline)
            {
                // std::cout may be captured; the C stream is not.
                std::printf("[FAIL] a stop sent at once after go was lost: the search never ended\n");
                std::fflush(stdout);
                std::_Exit(1);
            }
            std::this_thread::sleep_for(10ms);
        }
    }};

    constexpr int kIterations = 300;
    int stopped = 0, ponders_stopped = 0, restarted = 0, new_games = 0, new_positions = 0, helpers_stopped = 0;
    for (int i = 0; i < kIterations; ++i)
    {
        {
            CapturedOutput output;
            ProcessInput(game, "position startpos");
            ProcessInput(game, "go infinite");
            ProcessInput(game, "stop"); // joins the search, which prints its bestmove first
            stopped += LinesStartingWith(output.Text(), "bestmove ").size() == 1 ? 1 : 0;
        }
        {
            CapturedOutput output;
            ProcessInput(game, "position startpos");
            ProcessInput(game, "go ponder");
            ProcessInput(game, "stop"); // releases the ponder-wait too
            ponders_stopped += LinesStartingWith(output.Text(), "bestmove ").size() == 1 ? 1 : 0;
        }
        {
            CapturedOutput output;
            ProcessInput(game, "position startpos");
            ProcessInput(game, "go infinite");
            ProcessInput(game, "go depth 1"); // stops the first search, then starts a short one
            game.StopThinking();
            restarted += LinesStartingWith(output.Text(), "bestmove ").size() == 2 ? 1 : 0;
        }
        {
            CapturedOutput output;
            ProcessInput(game, "position startpos");
            ProcessInput(game, "go infinite");
            ProcessInput(game, "ucinewgame");
            new_games += LinesStartingWith(output.Text(), "bestmove ").size() == 1 ? 1 : 0;
        }
        {
            CapturedOutput output;
            ProcessInput(game, "position startpos");
            ProcessInput(game, "go infinite");
            ProcessInput(game, "position startpos moves e2e4"); // stops the search before it rewrites the stack
            new_positions += LinesStartingWith(output.Text(), "bestmove ").size() == 1 &&
                                     game.CurrentPosition().ToString() ==
                                         "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1"
                                 ? 1
                                 : 0;
        }
    }
    // Lazy SMP: a stop that lands before the main thread has launched its helpers, or while they run.
    Run(game, {"setoption name Threads value 3"});
    constexpr int kHelperIterations = 100;
    for (int i = 0; i < kHelperIterations; ++i)
    {
        CapturedOutput output;
        ProcessInput(game, "position startpos");
        ProcessInput(game, "go infinite");
        ProcessInput(game, "stop");
        helpers_stopped += LinesStartingWith(output.Text(), "bestmove ").size() == 1 ? 1 : 0;
    }
    Run(game, {"setoption name Threads value 1"});
    is_finished.store(true);
    watchdog.join();

    Check(stopped == kIterations, std::format("go infinite + stop at once: {}/{} answered", stopped, kIterations));
    Check(ponders_stopped == kIterations,
          std::format("go ponder + stop at once: {}/{} answered", ponders_stopped, kIterations));
    Check(restarted == kIterations,
          std::format("go infinite + go depth 1 at once: {}/{} answered twice", restarted, kIterations));
    Check(new_games == kIterations,
          std::format("go infinite + ucinewgame at once: {}/{} answered", new_games, kIterations));
    Check(new_positions == kIterations,
          std::format("go infinite + position at once: {}/{} answered", new_positions, kIterations));
    Check(helpers_stopped == kHelperIterations,
          std::format("Threads 3, go infinite + stop at once: {}/{} answered", helpers_stopped, kHelperIterations));
}

/// @brief A `go` value that is not an integer, or missing, is ignored with its keyword: the engine neither throws
/// (std::stoi once ended it on `go depth abc`) nor takes a value from it, and the rest of the line still counts.
void MalformedGoValues(Game &game)
{
    Run(game, {"setoption name OwnBook value false", "setoption name Threads value 1"});

    struct Case
    {
        const char *line_; ///< The go command.
        ChessClock::ClockType
                  clock_type_; ///< The clock it must leave (a fresh position's: kStandard, 5 min, depth 10).
        int       depth_;      ///< The depth it must leave.
        long long remaining_;  ///< The remaining time (ms) it must leave.
        uint64_t  max_nodes_;  ///< The node budget it must leave.
    };

    constexpr long long kFiveMinutes = 300000;
    const Case          cases[]      = {
        {"go depth abc", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go depth 3x", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go depth +-3", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go depth", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go movetime", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go movetime soon", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go wtime x", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go wtime 99999999999999999999", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go nodes abc", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go movestogo x winc y", ChessClock::kStandard, 10, kFiveMinutes, 0},
        {"go movetime x depth 3", ChessClock::kFixedDepth, 3, kFiveMinutes, 0},
        {"go depth +4", ChessClock::kFixedDepth, 4, kFiveMinutes, 0},
        {"go wtime 1500 btime oops", ChessClock::kStandard, 10, 1500, 0},
    };
    for (const Case &test_case : cases)
    {
        bool        is_ignored = false;
        std::string out;
        {
            CapturedOutput output; // released before Check prints, or the result line would be captured too
            ProcessInput(game, "position startpos");
            ProcessInput(game, test_case.line_); // must not throw
            const ChessClock &clock = game.time_control_;
            is_ignored              = clock.clock_type_ == test_case.clock_type_ && clock.depth_ == test_case.depth_ &&
                                      clock.remaining_time_.count() == test_case.remaining_ &&
                                      clock.max_nodes_ == test_case.max_nodes_;
            ProcessInput(game, "stop");
            out = output.Text();
        }
        Check(is_ignored && IsLegal(game, BestMove(out)),
              std::format("{}: a malformed or missing value is ignored with its keyword, and stop answers",
                          test_case.line_),
              out);
    }

    // Numeric options and bench take the same rule: a malformed value changes nothing.
    Run(game,
        {"setoption name Threads value 2", "setoption name Threads value lots", "setoption name Threads value 3x"});
    Check(game.thread_count_ == 2, "setoption Threads <not a number>: the thread count is left as it was");
    Run(game, {"setoption name Threads value +1"});
    Check(game.thread_count_ == 1, "setoption Threads +1: a leading plus is read");
    Run(game, {"setoption name Move Overhead value 120", "setoption name Move Overhead value soon"});
    Check(game.move_overhead_ == ChessClock::Duration{120}, "setoption Move Overhead <not a number>: left as it was");
    Run(game, {"setoption name Move Overhead value 30"});
    // Resize empties the table, so a filled table that stays filled was not resized.
    Run(game, {"position startpos"});
    bool is_complete = false;
    SearchToBestMove(game, "go depth 4", is_complete);
    Run(game, {"setoption name Hash value big"});
    Check(is_complete && game.transposition_table_.UsageStats().first > 0,
          "setoption Hash <not a number>: the table is not resized (it keeps its entries)");

    Check(ParseInteger("12") == 12 && ParseInteger("-7") == -7 && ParseInteger("+5") == 5 && ParseInteger("0") == 0,
          "ParseInteger reads a whole signed integer");
    Check(!ParseInteger("") && !ParseInteger("+") && !ParseInteger("-") && !ParseInteger("+-1") &&
              !ParseInteger("1 2") && !ParseInteger(" 1") && !ParseInteger("9223372036854775808"),
          "ParseInteger refuses anything else, and an overflow");
    Check(SaturateToInt(5'000'000'000LL) == std::numeric_limits<int>::max() &&
              SaturateToInt(-5'000'000'000LL) == std::numeric_limits<int>::min() && SaturateToInt(-3) == -3,
          "SaturateToInt saturates rather than wraps");
}

void RootShortcuts(Game &game, const std::string &book_path)
{
    bool is_complete = false;

    // A book move: returned at once, with no search and so no ponder move.
    Check(game.book_.Initialize(book_path), "the shipped opening book loads");
    Run(game, {"setoption name OwnBook value true", "position startpos"});
    std::string out = SearchToBestMove(game, "go depth 20", is_complete);
    Check(is_complete && IsLegal(game, BestMove(out)) && !Contains(out, "info depth") && !Contains(out, " ponder "),
          "OwnBook true at the start: a book move at once, no search, no ponder move", out);
    Run(game, {"setoption name OwnBook value false"});

    // A forced move: the only legal move is played without a search.
    Run(game, {"position fen k7/8/1K6/8/8/8/8/7R b - - 0 1"});
    out = SearchToBestMove(game, "go depth 20", is_complete);
    Check(is_complete && BestMove(out) == "a8b8" && !Contains(out, " ponder ") && !Contains(out, "info depth"),
          "a single legal move: bestmove a8b8 at once, with no search", out);

    // No legal move at the root, checkmate or stalemate: every `go` is answered `bestmove 0000`, as the Go engine
    // answers, with no info line and no move played into the game. A host analyzing a finished game's last
    // position waited for ever when the engine said nothing, and went on waiting through `stop` and `isready`.
    for (const char *position : {"position fen k7/1Q6/1K6/8/8/8/8/8 b - - 0 1",  // checkmated
                                 "position fen 7k/5Q2/6K1/8/8/8/8/8 b - - 0 1"}) // stalemated
    {
        Run(game, {position});
        const std::size_t ply_count = game.positions_.size();
        const auto        hash      = game.CurrentPosition().hash_;
        for (const char *go_line : {"go depth 5", "go wtime 10000 btime 10000", "go movetime 500", "go nodes 1000",
                                    "go searchmoves e2e4 depth 3", "go infinite"})
        {
            out = SearchToBestMove(game, go_line, is_complete);
            Check(is_complete && LinesStartingWith(out, "bestmove ") == std::vector<std::string>{"bestmove 0000"} &&
                      !Contains(out, "info "),
                  std::string{position} + ", " + go_line + ": bestmove 0000 at once, with no info line", out);
            Check(game.positions_.size() == ply_count && game.CurrentPosition().hash_ == hash,
                  std::string{position} + ", " + go_line + ": no move is played into the game");
        }
        // A ponder search is still held until the GUI resolves it, then answered the same way. The check is made
        // once the capture is gone: while it is alive, std::cout is its buffer, and the result line would vanish.
        for (const char *resolving_line : {"stop", "ponderhit"})
        {
            bool is_held = false;
            {
                CapturedOutput output;
                ProcessInput(game, "go ponder wtime 10000 btime 10000");
                is_held = !output.WaitFor("bestmove", std::chrono::milliseconds{200});
                ProcessInput(game, resolving_line);
                is_complete = output.WaitFor("bestmove", kSearchTimeout);
                game.StopThinking();
                out = output.Text();
            }
            Check(is_held && is_complete &&
                      LinesStartingWith(out, "bestmove ") == std::vector<std::string>{"bestmove 0000"} &&
                      !Contains(out, "info "),
                  std::string{position} + ", go ponder + " + resolving_line +
                      ": held until resolved, then bestmove 0000",
                  out);
        }
        // And again after `stop` and `isready`: the engine answers every `go`, not only the first.
        Run(game, {"stop", "isready"});
        out = SearchToBestMove(game, "go depth 3", is_complete);
        Check(is_complete && BestMove(out) == "0000", std::string{position} + ": a later go is answered too", out);
    }

    // Mate scores either way round, and a stalemating move inside the tree.
    Run(game, {"position fen k7/6p1/1K6/8/8/8/8/7R b - - 0 1"});
    out = SearchToBestMove(game, "go depth 4", is_complete);
    Check(is_complete && Contains(out, "score mate -"), "being mated: the score is reported as a negative mate", out);
    Run(game, {"position fen k7/8/1K6/8/8/8/8/7R w - - 0 1"});
    out = SearchToBestMove(game, "go depth 4", is_complete);
    Check(is_complete && BestMove(out) == "h1h8" && Contains(out, "score mate  1"), "mate in one: h1h8, score mate 1",
          out);
    Run(game, {"position fen k7/8/1K6/8/8/8/8/2Q5 w - - 0 1"});
    out = SearchToBestMove(game, "go depth 3", is_complete);
    Check(is_complete && BestMove(out) != "c1c7", "a stalemating move is searched and not chosen", out);

    // Insufficient material: every leaf is a draw.
    Run(game, {"position fen 8/8/4k3/8/8/2N1K3/8/8 w - - 0 1"});
    out = SearchToBestMove(game, "go depth 4", is_complete);
    Check(is_complete && Contains(out, "score cp    0"), "king and knight against king: scored as a draw", out);
}

void BookCommands(Game &game)
{
    const std::string book_path = WriteTempFile("pawnstar_uci_book.book", "e2e4 e7e5 f2f4? e5f4\ne2e4 e7e5 g1f3\n");
    game.book_.Free();
    Check(game.book_.Initialize(book_path), "a small book with a questionable move loads");
    const std::string at_start = Run(game, {"position startpos", "bookmoves"});
    Check(Contains(at_start, "MOVE   COUNT") && Contains(at_start, "e2e4") && Contains(at_start, "  2"),
          "bookmoves at the start: e2e4, seen twice");
    const std::string after_e5 = Run(game, {"position startpos moves e2e4 e7e5", "bookmoves"});
    Check(Contains(after_e5, "g1f3") && Contains(after_e5, "f2f4?") && Contains(after_e5, "questionable"),
          "bookmoves after 1.e4 e5: g1f3, and f2f4? flagged questionable");
    Check(Run(game, {"position fen 4k3/8/8/8/8/8/8/4K3 w - - 0 1", "bookmoves"}).empty(),
          "bookmoves out of the book: prints nothing");
    Check(Run(game, {"freebook", "position startpos", "bookmoves"}).empty(), "freebook: the book is gone");
    std::remove(book_path.c_str());
}

void Bench(Game &game)
{
    const std::string              plain = Run(game, {"bench 3"});
    const std::vector<std::string> lines = LinesStartingWith(plain, "");
    Check(!lines.empty() && Contains(lines.back(), " nodes ") && lines.back().ends_with(" nps"),
          "bench 3: ends with '<nodes> nodes <nps> nps'");
    SetEnvironment("PAWNSTAR_BENCH_DEBUG", "1");
    const std::string debug = Run(game, {"bench 2"});
    SetEnvironment("PAWNSTAR_BENCH_DEBUG", "");
    Check(Contains(debug, "### pos 01 bm=") && Contains(debug, "### pos 16 bm="),
          "PAWNSTAR_BENCH_DEBUG: each position's bestmove and node count");
#if DEBUGX
    Check(Contains(debug, "DEBUGX"), "PAWNSTAR_BENCH_DEBUG: each position's diagnostic counters");
#endif
    Check(game.thread_count_ == 1 && !game.use_own_book_, "bench restores Threads and OwnBook");
}

void DefaultThreads()
{
    SetEnvironment("PAWNSTAR_THREADS", "3");
    Check(Game::ComputeDefaultThreads() == 3, "PAWNSTAR_THREADS=3: three threads by default");
    SetEnvironment("PAWNSTAR_THREADS", "100000");
    Check(Game::ComputeDefaultThreads() == kMaxSearchThreads, "PAWNSTAR_THREADS=100000: clamped to the maximum");
    SetEnvironment("PAWNSTAR_THREADS", "0");
    const int hardware = Game::ComputeDefaultThreads();
    Check(hardware >= 1 && hardware <= kMaxSearchThreads, "PAWNSTAR_THREADS=0: ignored, the hardware's count");
    SetEnvironment("PAWNSTAR_THREADS", "");
}

void NewGame(Game &game)
{
    Run(game, {"position startpos moves e2e4"});
    bool is_complete = false;
    SearchToBestMove(game, "go depth 3", is_complete);
    Run(game, {"ucinewgame"});
    Check(game.transposition_table_.UsageStats().first == 0 && game.positions_.size() == 1 &&
              game.CurrentPosition().ToString() == "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
          "ucinewgame: an empty table and the start position");
}
} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        return test_report::Summary("UCI COMMANDS: skipped (no net supplied)");
    }
    const std::string net_path = argv[1];
    auto              game_ptr = std::make_unique<Game>();
    Game             &game     = *game_ptr;
    if (!game.nnue_network_.Load(net_path))
    {
        test_report::Check(false, std::format("UCI COMMANDS: failed to load net '{}'", net_path));
        return test_report::ExitCode();
    }
    game.thread_count_ = 1;

    HandshakesAndDiagnostics(game);
    Positions(game);
    FiftyMoveClock(game);
    Options(game);
    NetLoading(game, net_path);
    StopRaces(game); // first: its watchdog turns a lost stop into a failure, where a later search would just hang
    Searches(game);
    OrderingPassUnderAHardLimit(game);
    MalformedGoValues(game);
    RootShortcuts(game, "pawnstar.book");
    BookCommands(game);
    Bench(game);
    DefaultThreads();
    NewGame(game);

    return test_report::Summary("UCI COMMANDS: every command, option and go parameter through ProcessInput");
}
