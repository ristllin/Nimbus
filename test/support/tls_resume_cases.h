#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "sys/tls_resume.h"

// The rules of src/sys/tls_resume.cpp as cases (lane E2-TLS1), run twice: against a small stand-in of mbedTLS in the
// native suite (test_tls_resume), and against the library's own sources and IDF's own certificate bundle in
// tools/tls_resume_lab. The stand-in is only as good as the second run says.
//
// A Lib has: Server (made from a Spec; loseKeys(), and the switches of ServerNow), Outcome dial(Server&, const Dial&),
// and noMemory(bool): the library's allocations fail from now on, for the copy of an offered session only.
namespace tlscases {

inline int64_t g_nowSec = 1000;   // the stand-in for esp_timer_get_time, in seconds
inline uint32_t g_ground = 0;     // where the device stands: each Lib's main defines tlsresume::groundNow with it

struct Spec {
  const char* name = "api.example.com";   // the certificate's
  bool trusted = true;                    // its root is in the bundle
  bool tickets = true, ids = false;       // how it takes a session back
  bool cbc = false;                       // speaks a CBC suite only, the kind encrypt-then-MAC is for
  uint32_t hint = 86400;                  // its word on a ticket's life, seconds
  size_t pad = 0;                         // makes its tickets longer
};
struct ServerNow {
  bool renews = false;      // gives a new ticket in a short handshake too
  bool givesNone = false;   // announces a ticket and sends none
  bool pretends = false;    // says it took the session, without having its secret
  bool etm = true;          // agrees encrypt-then-MAC
};
enum class Check { Bundle, Off, Optional, OwnRoot, OwnRootToo, OwnCallback, OwnContextCallback, OwnCertificate };
constexpr Check kOtherChecks[] = {Check::Off,         Check::Optional,           Check::OwnRoot,       Check::OwnRootToo,
                                  Check::OwnCallback, Check::OwnContextCallback, Check::OwnCertificate};
constexpr uintptr_t kForeignMark = 0x3FC901BB;   // a pointer another library keeps in its context; its low half is 443
struct Dial {
  std::string host = "api.example.com";
  Check check = Check::Bundle;
  uint16_t port = 443;
  bool goOn = true;                 // the caller says so
  bool lately = false;              // but only from a session that proved itself a moment ago
  uint32_t ground = 7;              // the access point and the clock when the dial begins
  uint32_t groundAtHello = 7;       // and when its hello goes out, a lookup and a connect later
  enum { Finish, Cut, Hang, Vanish } end = Finish;   // the handshake; Vanish: never heard of again, not even closed
  // A short connection after its handshake: a word each way, or what else happens. A whole one always gets its word.
  // Unread: the answer came, and the device closes without reading it.
  enum Then { Answer, Alert, Close, Silence, WriteFails, LetGo, Unread } then = Answer;
  bool sameClient = false;          // the client of the dial before, dialing again
  std::function<void()> midway;     // runs when the hello is out
  std::function<void()> late;       // runs inside the handshake's last step
  std::function<void()> unanswered; // runs when the handshake is over and nothing was answered yet
};
struct Outcome {
  bool ok = false;        // the handshake finished and a word went both ways
  bool offered = false;   // the server was shown a session
  bool shorter = false;   // and went on from it: no certificate
  bool secret = false;    // the open connection still has the session's master secret
};
template <class Session>
bool hasSecret(const Session& s) {
  for (const unsigned char b : s.master)
    if (b) return true;
  return false;
}

using Report = void (*)(const char* what, bool held);

template <class Lib>
class Cases {
 public:
  using Server = typename Lib::Server;
  Cases(Lib& lib, Report report) : lib_(lib), report_(report) {}

  void all() {
    goesOn();
    anOpenConnectionHoldsNoSecret();
    onlyACheckedDialKeeps();
    onlyACheckedDialIsOffered();
    onlyTheSameHostAndPort();
    onlyWhereTheCallerSaysSo();
    forgottenWhenTheGroundMoves();
    theAgeCountsFromTheCertificate();
    aShortOneKeepsNothingNew();
    aTryThatFailsIsNotRepeated();
    aShortOneIsProvedByItsFirstAnswer();
    aServerThatAlwaysBreaksThere();
    aCallerWithOneTryOnly();
    twoFailuresInARowRestTheHost();
    twoAtOnceAreNoFailure();
    theRestOutlivesOtherHosts();
    aServerThatRefuses();
    anAttackerInTheMiddle();
    aFewHosts();
    whatIsUnclearIsWhole();
  }

  void goesOn() {
    fresh();
    Server s{Spec()};
    want("the first dial is whole", whole(s) && !last_.offered);
    want("the second goes on", shorter(s));
    for (int i = 0; i < 20; ++i)
      if (!shorter(s)) return want("and twenty more", false);
    want("and twenty more", true);
    Spec byId;
    byId.tickets = false;
    byId.ids = true;
    byId.name = "id.example";
    Server t(byId);
    want("a server with session ids: whole, then on", whole(t, at("id.example")) && shorter(t, at("id.example")));
  }

  // Review L1: the poll's connection may stay open past the session's hour, and past a changed setting. The secret of all
  // that hour's connections is not in it: only the table has one, and that is wiped.
  void anOpenConnectionHoldsNoSecret() {
    fresh();
    Server s{Spec()};
    want("a whole one that was kept", whole(s) && !last_.secret);
    want("a short one", shorter(s) && !last_.secret);
    Dial d;
    for (const auto when : {&Dial::midway, &Dial::late}) {
      fresh();
      d = Dial();
      d.*when = [] { nimbus::tlsresume::forget(); };
      want("a short one that everything was forgotten in", whole(s) && shorter(s, d) && !last_.secret);
      want("a whole one too", whole(s, d) && !last_.offered && !last_.secret);
    }
    d = Dial();
    d.check = Check::Off;
    want("one that is not checked", whole(s, d) && !last_.secret);
    d = Dial();
    d.goOn = false;
    want("a dial nobody marked is left to the library: its secret is its own", whole(s, d) && last_.secret);
  }

  // R1.
  void onlyACheckedDialKeeps() {
    for (const Check c : kOtherChecks) {
      fresh();
      Server s{Spec()};
      Dial d;
      d.check = c;
      want("a dial that is not checked by the bundle: whole", whole(s, d));
      want("the next one of its kind too, with nothing offered", whole(s, d) && !last_.offered);
      want("and a checked one finds nothing either", whole(s) && !last_.offered);
    }
    fresh();
    Spec wrong;
    wrong.name = "other.example";
    Server w(wrong);
    want("a certificate for another name: no connection", !run(w).ok);
    want("nothing is kept of it", !run(w).ok && !last_.offered);
    Spec stranger;
    stranger.trusted = false;
    Server u(stranger);
    want("a certificate of an unknown root: no connection", !run(u).ok && !run(u).ok && !last_.offered);
  }

  // R2.
  void onlyACheckedDialIsOffered() {
    for (const Check c : kOtherChecks) {
      fresh();
      Server s{Spec()};
      want("a checked session", whole(s) && shorter(s));
      Dial d;
      d.check = c;
      want("is not offered in a dial set up in another way", whole(s, d) && !last_.offered);
      want("and still serves the checked one", shorter(s));
    }
  }

  // R3.
  void onlyTheSameHostAndPort() {
    fresh();
    Spec any;
    any.name = "*.example.com";
    Server s(any);
    want("one host", whole(s, at("a.example.com")));
    want("another host of the same server starts from nothing", whole(s, at("b.example.com")) && !last_.offered);
    want("so does another port", whole(s, at("a.example.com", 8443)) && !last_.offered);
    want("each goes on by itself", shorter(s, at("a.example.com")) && shorter(s, at("b.example.com")) &&
                                       shorter(s, at("a.example.com", 8443)));
    want("a name is taken letter for letter", whole(s, at("A.example.com")) && !last_.offered);
  }

  // R11.
  void onlyWhereTheCallerSaysSo() {
    fresh();
    Server s{Spec()};
    Dial plain;
    plain.goOn = false;
    want("a dial whose caller does not say so is whole", whole(s, plain));
    want("and leaves nothing", whole(s) && !last_.offered);
    want("and is offered nothing", whole(s, plain) && !last_.offered);
    want("others are not disturbed by it", shorter(s));
  }

  // R5.
  void forgottenWhenTheGroundMoves() {
    fresh();
    Server s{Spec()};
    want("kept", whole(s) && shorter(s));
    nimbus::tlsresume::forget();
    want("the trust setting changed: from nothing", whole(s) && !last_.offered);
    Dial d;
    d.ground = d.groundAtHello = 8;
    want("another access point, or the clock was set: from nothing", whole(s, d) && !last_.offered);
    d.groundAtHello = 9;
    want("it changed during the name's lookup: nothing goes out", whole(s, d) && !last_.offered);
    d.ground = 9;
    want("and nothing of that dial was kept", whole(s, d) && !last_.offered);
    want("then on, there", shorter(s, d));
    d.midway = [] { nimbus::tlsresume::forget(); };
    want("a change while a short dial is under way: it finishes", shorter(s, d));
    d.midway = nullptr;
    want("but its session is gone", whole(s, d) && !last_.offered);
    for (const auto when : {&Dial::midway, &Dial::late}) {
      fresh();
      d.*when = [] { nimbus::tlsresume::forget(); };
      want("a change while a whole dial is under way: it finishes", whole(s, d));
      d.*when = nullptr;
      want("and keeps nothing", whole(s, d) && !last_.offered);
    }
  }

  // R6.
  void theAgeCountsFromTheCertificate() {
    struct Row {
      uint32_t hint, life;
    };
    for (const Row r : {Row{300, 300}, Row{3599, 3599}, Row{86400, 3600}, Row{0, 3600}, Row{0xFFFFFFF0u, 3600}}) {
      fresh();
      Spec sp;
      sp.hint = r.hint;
      Server s(sp);
      want("kept", whole(s));
      bool all = true;
      for (uint32_t t = 0; t + 100 < r.life; t += 100) {   // short ones all the way do not make it younger
        g_nowSec += 100;
        all = shorter(s) && all;
      }
      g_nowSec += r.life - 1 - (r.life - 1) / 100 * 100;
      want("it serves until the server's word is up, an hour at most", all && shorter(s));
      g_nowSec += 1;
      want("and then no more", whole(s) && !last_.offered);
    }
  }

  // R7.
  void aShortOneKeepsNothingNew() {
    fresh();
    Server s{Spec()};
    want("kept", whole(s));
    s.now.renews = true;
    g_nowSec += 3000;
    want("a short one with a new ticket", shorter(s));
    g_nowSec += 599;
    want("the old one still serves", shorter(s));
    g_nowSec += 1;
    want("and ends an hour after the certificate", whole(s) && !last_.offered);
  }

  // R8.
  void aTryThatFailsIsNotRepeated() {
    for (const auto how : {Dial::Cut, Dial::Hang}) {
      fresh();
      Server s{Spec()};
      want("kept", whole(s));
      Dial d;
      d.end = how;
      want("a short handshake that is cut, or never comes back", !run(s, d).ok && last_.offered);
      want("the next one is whole", whole(s) && !last_.offered);
      want("and serves again", shorter(s));
      Dial again;
      again.sameClient = true;
      want("the same client's next try is whole too", !run(s, d).ok && whole(s, again) && !last_.offered && shorter(s));
    }
    for (const auto how : {Dial::Hang, Dial::Vanish}) {
      fresh();
      Spec any;
      any.name = "*.example.com";
      Server s(any);
      Dial a = at("a.example.com"), b = at("b.example.com");
      want("two hosts", whole(s, a) && whole(s, b));
      a.end = how;
      b.sameClient = true;
      want("a client that hung at one goes on at the other", !run(s, a).ok && shorter(s, b));
      a.end = Dial::Finish;
      want("each is as it was left: one whole, one short", whole(s, a) && !last_.offered && shorter(s, at("b.example.com")));
    }
  }

  // Review K3 and K6. In a short handshake the device speaks last, so "finished" is nobody's word that it was understood.
  void aShortOneIsProvedByItsFirstAnswer() {
    for (const auto then : {Dial::Alert, Dial::Close, Dial::Silence, Dial::WriteFails}) endsBeforeItsAnswer(then);
    givenUpOrUnread();
  }
  bool lost(Server& s, const Dial& bad) { return !run(s, bad).ok && last_.offered; }
  bool wholeAndNew(Server& s) { return whole(s) && !last_.offered; }
  void endsBeforeItsAnswer(typename Dial::Then then) {
    fresh();
    Server s{Spec()};
    Dial bad;
    bad.then = then;
    want("kept", whole(s));
    want("a short one that never answers", lost(s, bad));
    want("the next is whole", wholeAndNew(s));
    want("a good one starts the count again", shorter(s) && lost(s, bad) && whole(s) && shorter(s));
    want("two in a row", lost(s, bad) && whole(s) && lost(s, bad));
    want("rest the host for an hour", whole(s) && wholeAndNew(s));
    g_nowSec += 3599;
    want("all of it", whole(s) && wholeAndNew(s));
    g_nowSec += 1;
    want("then it is tried again", whole(s) && shorter(s));
  }
  void givenUpOrUnread() {
    fresh();
    Server s{Spec()};
    Dial poll;
    poll.then = Dial::LetGo;
    want("kept", whole(s));
    for (int i = 0; i < 5; ++i) {
      want("a long poll the device gives up itself", !run(s, poll).ok && last_.offered);
      want("proves nothing: the next is whole", whole(s) && !last_.offered);
    }
    want("and is no failure", shorter(s));
    Dial unread;
    unread.then = Dial::Unread;
    want("an answer that came counts, read or not", !run(s, unread).ok && last_.offered && shorter(s));
  }
  // The review's own run: one dial a minute at a server that never answers a short connection. 3 of 130 were usable.
  void aServerThatAlwaysBreaksThere() {
    for (const auto then : {Dial::Alert, Dial::Silence}) {
      fresh();
      Server s{Spec()};
      Dial d;
      d.then = then;
      int lost = 0;
      for (int minute = 0; minute < 180; ++minute, g_nowSec += 60) lost += !run(s, d).ok;
      want("two lost tries an hour, not every dial", lost >= 2 && lost <= 6);
    }
  }

  // R11, the callers with time for one try (lane E2-TLS2): they go on from a session that a short connection has proved in the
  // last two minutes, by an answer that was read. From no other one.
  void aCallerWithOneTryOnly() {
    fresh();
    Server s{Spec()};
    Dial one;
    one.lately = true;
    want("no session yet: whole", whole(s, one) && !last_.offered);
    want("one that was only made: whole", whole(s, one) && !last_.offered);
    want("a caller with more tries takes it", shorter(s));
    want("proved a moment ago: on", shorter(s, one));
    g_nowSec += 119;
    want("and two minutes long", shorter(s, one));
    g_nowSec += 119;
    want("each answer proves it again, its own too", shorter(s, one));
    g_nowSec += 120;
    want("no longer", whole(s, one) && !last_.offered);
    want("its new session serves others", shorter(s));
    g_nowSec += 130;
    Outcome meanwhile;
    Dial first;
    first.unanswered = [&] { meanwhile = lib_.dial(s, one); };
    want("another connection's handshake alone proves nothing", shorter(s, first) && meanwhile.ok && !meanwhile.offered);
    provedNoMore(one);
  }
  void provedNoMore(const Dial& one) {
    const auto provedNew = [&](Server& s) {
      fresh();
      return whole(s) && shorter(s) && shorter(s, one);
    };
    for (const auto then : {Dial::Alert, Dial::Close, Dial::Silence, Dial::WriteFails, Dial::LetGo}) {
      Server s{Spec()};
      Dial bad;
      bad.then = then;
      want("proved", provedNew(s));
      want("then one that is never answered", !run(s, bad).ok && last_.offered);
      want("whole, and its session is only made", whole(s, one) && whole(s, one) && !last_.offered);
    }
    Server s{Spec()};
    want("proved", provedNew(s));
    s.loseKeys();
    want("a server that lost its keys: whole, in the same connection", whole(s, one) && last_.offered);
    want("the new session is only made", whole(s, one) && !last_.offered);
    want("proved", provedNew(s));
    nimbus::tlsresume::forget();
    want("everything forgotten: whole", whole(s, one) && !last_.offered);
    want("proved", provedNew(s));
    Dial breaks = one;
    breaks.then = Dial::Alert;
    want("its own try that breaks", !run(s, breaks).ok && last_.offered);
    want("costs that one: whole until others have proved a session again", whole(s, one) && whole(s, one) && shorter(s) && shorter(s, one));
  }

  // R9.
  void twoFailuresInARowRestTheHost() {
    fresh();
    Server s{Spec()};
    Dial cut;
    cut.end = Dial::Cut;
    want("one failure", whole(s) && !run(s, cut).ok && whole(s));
    want("and a good one between start the count again", shorter(s) && !run(s, cut).ok && whole(s) && shorter(s));
    want("two in a row", !run(s, cut).ok && last_.offered && whole(s) && !run(s, cut).ok && last_.offered);
    want("and the host gets whole handshakes", whole(s) && whole(s) && !last_.offered);
    g_nowSec += 3599;
    want("for an hour", whole(s) && whole(s) && !last_.offered);
    g_nowSec += 1;
    want("then it is tried again", whole(s) && shorter(s));
    want("other hosts never stopped", otherHostWorks());
  }

  // Review K8: two good dials that overlap at one host (the second finds the session out) are not two failures.
  void twoAtOnceAreNoFailure() {
    fresh();
    Server s{Spec()};
    want("kept", whole(s));
    for (int i = 0; i < 3; ++i) {
      Dial first;
      bool second = false;
      first.midway = [&] {
        const Outcome o = lib_.dial(s, Dial());
        second = o.ok && !o.offered;
      };
      want("the first goes on, the second is whole", shorter(s, first) && second);
    }
    want("and the host does not rest", shorter(s));
    Dial gone;
    gone.end = Dial::Vanish;   // closed while another task was in the table: nobody could tell
    run(s, gone);
    want("one nobody heard of again blocks nothing", whole(s) && !last_.offered && shorter(s));
  }
  // Review K8: a host that breaks on sessions, in rotation with more hosts than the table has places.
  void theRestOutlivesOtherHosts() {
    for (const int others : {4, 7, 8, 12}) {
      fresh();
      Spec any;
      any.name = "*.example.com";
      Server s(any), bad{Spec()};
      Dial breaks;
      breaks.then = Dial::Alert;
      int lost = 0, shorts = 0;
      for (int round = 0; round < 40; ++round, g_nowSec += 60) {
        for (int i = 0; i < 2; ++i) lost += !run(bad, breaks).ok;
        for (int h = 0; h < others; ++h) shorts += shorter(s, at("h" + std::to_string(h) + ".example.com"));
      }
      want("two lost tries, whoever else is dialed", lost == 2);
      want("and up to seven other hosts are dialed short", others > 7 || shorts >= 38 * others);
    }
  }

  // R10.
  void aServerThatRefuses() {
    fresh();
    Server s{Spec()};
    want("kept", whole(s) && shorter(s));
    for (int i = 0; i < 3; ++i) {   // no fault of anybody: it never counts as a failure
      s.loseKeys();
      want("a server that lost its keys: a whole handshake in the same connection", whole(s) && last_.offered);
    }
    want("and its new ticket serves", shorter(s));
    for (int i = 0; i < 3; ++i) {
      s.loseKeys();
      s.now.givesNone = true;
      want("one that gives no new ticket", whole(s) && last_.offered);
      want("is not shown the old one again", whole(s) && !last_.offered);
      s.now.givesNone = false;
      want("until it gives one", whole(s) && !last_.offered);
    }
    want("which serves", shorter(s));
    fresh();   // review K5
    Spec old;
    old.cbc = true;
    Server c(old);
    want("a CBC suite with encrypt-then-MAC", whole(c) && shorter(c) && shorter(c));
    c.loseKeys();
    c.now.etm = false;
    want("a node that knows neither the session nor encrypt-then-MAC: whole, no error", whole(c) && last_.offered);
    want("and on", shorter(c));
    c.loseKeys();
    c.now.etm = true;
    want("and back", whole(c) && last_.offered && shorter(c));
  }

  // 1.5 of the lane's security part.
  void anAttackerInTheMiddle() {
    fresh();
    Server s{Spec()};
    Spec own;
    own.trusted = false;
    Server evil(own);
    want("kept", whole(s));
    want("one with a certificate of his own is refused, whatever was offered", !run(evil).ok && last_.offered);
    want("and so is the next try, whole", !run(evil).ok && !last_.offered);
    want("the real server again", whole(s) && shorter(s));
    s.now.pretends = true;
    want("one that says he took the session but has no secret fails", !run(s).ok && last_.offered);
    s.now.pretends = false;
    want("the real server again", whole(s) && shorter(s));
  }

  void aFewHosts() {
    fresh();
    Spec any;
    any.name = "*.example.com";
    Server s(any);
    const auto host = [](char c) { return at(std::string(1, c) + ".example.com"); };
    for (char c = 'a'; c <= 'h'; ++c) whole(s, host(c));
    want("the first of eight", shorter(s, host('a')));
    want("a ninth", whole(s, host('i')));
    bool others = shorter(s, host('a'));
    for (char c = 'c'; c <= 'i'; ++c) others = shorter(s, host(c)) && others;
    want("takes the place of the one unused longest", others && whole(s, host('b')) && !last_.offered);
  }

  // R12.
  void whatIsUnclearIsWhole() {
    fresh();
    Spec any;
    any.name = "*.example.com";
    Server s(any);
    const std::string tail = ".example.com";
    const std::string fits = std::string(63 - tail.size(), 'x') + tail, longer = "x" + fits;
    want("a name of 63 letters", whole(s, at(fits)) && shorter(s, at(fits)));
    want("a longer one is not kept", whole(s, at(longer)) && whole(s, at(longer)) && !last_.offered);
    fresh();
    Spec big;
    big.pad = 1200;
    Server b(big);
    want("a ticket over 1,024 bytes is not kept", whole(b) && whole(b) && !last_.offered);
    fresh();
    Server m{Spec()};
    want("kept", whole(m));
    lib_.noMemory(true);
    want("no memory for the copy: whole", whole(m) && !last_.offered);
    lib_.noMemory(false);
    want("and on again after it", shorter(m));
  }

 private:
  static Dial at(const std::string& host, uint16_t port = 443) {
    Dial d;
    d.host = host;
    d.port = port;
    return d;
  }
  static void fresh() { nimbus::tlsresume::forget(); }
  const Outcome& run(Server& s, const Dial& d = Dial()) { return last_ = lib_.dial(s, d); }
  bool whole(Server& s, const Dial& d = Dial()) { return run(s, d).ok && !last_.shorter; }
  bool shorter(Server& s, const Dial& d = Dial()) { return run(s, d).ok && last_.shorter; }
  bool otherHostWorks() {
    Spec o;
    o.name = "other.example";
    Server s(o);
    return whole(s, at("other.example")) && shorter(s, at("other.example"));
  }
  void want(const char* what, bool held) { report_(what, held); }

  Lib& lib_;
  Report report_;
  Outcome last_;
};

}  // namespace tlscases
