# What the tg_poll stack gate does not follow (engine 2, 22 Dec 2026)

`tools/release_gate/check_tg_poll_stack.py` reads the worst stack of the Telegram poll task from the built image
(method: `STACK-2026-11.md`). On an engine-2 image the debug line table is damaged: at a call of a `std::function` that the
compiler inlined, the reader loses the name `std::function<...>::operator()`, cannot tell which callbacks have that type, and
counts 512 B for whatever is behind it. That hid a photo's upload, every tool and every turn that is not a new message until
lane E2-PHO2.

- **Named by hand** (`tools/release_gate/tg_poll_stack.d/E2-PHO2.json`): every callback that starts a turn, runs a tool,
  uploads a photo or asks the summarizer. **A new callback of that weight needs a row there**, or the gate does not see it.
- **Not followed**: the 138 below (image `esp32s3-cyd-e2` at this lane's tip). "At the call" is the worst stack in use when it
  is called, "behind it" the deepest thing it can reach; both in bytes, of 24,576. With the deepest one counted in full, the
  first row leaves 4,544 B, over the floor of 4,096. A number after "x" is how many callbacks share the type: the figure is the
  deepest of them, so an upper bound. Calls through plain function pointers in libraries and drivers count 512 B too and are
  not listed.
- **To do, a lane of its own**: a reader that repairs the names. GDB has them (`maint info inline-frames <address>`), asked for
  our C++ calls first and again for each miss (a library's damaged unit makes it miss later addresses). It then joins callbacks
  by their type alone and reports some chains that cannot happen, so each of those needs a row before it can judge an image.

| At the call | Behind it | Together | Called by | The callback | The deepest behind it |
|---:|---:|---:|---|---|---|
| 10,176 | 9,856 | 20,032 | `CompactDriver::endManual` | `void (string, string)` x3 | a lambda of `buildJobDeps` |
| 10,928 | 8,960 | 19,888 | `HistoryTools::connectorHeld` | `bool (string, TurnCtx)` | a lambda of `historydev::tools` |
| 10,880 | 8,624 | 19,504 | a lambda of `ChatBinding::compactDeps` | `void (string, string, TokenUsage)` x4 | a lambda of `ChatBinding::deps` |
| 12,256 | 6,048 | 18,304 | `imageparts::fileCall` | `string (char const*)` x2 | a lambda of `deviceProviderDeps` |
| 9,184 | 8,896 | 18,080 | `truth::send` | `truth::ProbeResult (truth::ProbeRequest)` x2 | a lambda of `Binding::counted` |
| 7,552 | 9,728 | 17,280 | `ChatBinding::failoverTargets` | `void (FailoverAsk, vector<HeadSlot>&)` | a lambda of `newBinding` |
| 10,896 | 6,320 | 17,216 | `wholeText` | `Status (string, string&)` x2 | a lambda of `PlainEngine::rebuildLast` |
| 6,640 | 10,448 | 17,088 | `PlainHooks::runBeforeDeliver` | `DeliverDecision (DeliverCtx)` | a lambda of `installTruth` |
| 10,528 | 6,336 | 16,864 | `CompactDriver::planIfDue` | `EngineSettings ()` x2 | a lambda of `ChatBinding::compactDeps` |
| 7,232 | 9,616 | 16,848 | `ChatBinding::deliverReply` | `string (string, string)` x3 | a lambda of `gateDeps` |
| 6,736 | 9,728 | 16,464 | `TurnRun::open` | `Status (TurnCtx, TurnSetup&)` x3 | a lambda of `Fire::engineDeps` |
| 5,488 | 10,000 | 15,488 | `PlainHooks::runAfterDeliver` | `void (DeliveredCtx)` x2 | a lambda of `installTruth` |
| 5,584 | 9,840 | 15,424 | `deliverHeld` | `Status (DeliverInput, DeliverOutcome&)` x5 | a lambda of `ChatBinding::resumeDeps` |
| 9,376 | 6,032 | 15,408 | `providerTools` | `vector<ConnectorInfo> ()` | a lambda of `newBinding` |
| 5,488 | 9,840 | 15,328 | `TurnRun::deliver` | `Status (DeliverInput, DeliverOutcome&)` x5 | a lambda of `ChatBinding::resumeDeps` |
| 9,152 | 6,000 | 15,152 | `RecentFilesBlock::rebuild` | `bool (vector<RecentFile>&)` | a lambda of `newBinding` |
| 5,408 | 9,728 | 15,136 | `TurnRun::close` | `Status (TurnCtx, TurnSetup&)` x3 | a lambda of `Fire::engineDeps` |
| 5,376 | 9,664 | 15,040 | `TurnRun::report` | `void (ProgressEvent)` x3 | a lambda of `ChatBinding::deps` |
| 5,056 | 9,840 | 14,896 | `PlainEngine::runTurn` | `Status (DeliverInput, DeliverOutcome&)` x5 | a lambda of `ChatBinding::resumeDeps` |
| 12,192 | 2,656 | 14,848 | `heldFrom` | `bool (u32)` x3 | a lambda of `sys::quiesceCardNow` |
| 6,128 | 8,624 | 14,752 | `TurnRun::askNow` | `void (string, string, TokenUsage)` x4 | a lambda of `ChatBinding::deps` |
| 4,896 | 9,856 | 14,752 | `ChatBinding::turnDone` | `void (string, string)` x3 | a lambda of `buildJobDeps` |
| 8,224 | 6,416 | 14,640 | `ConnectorTools::resolve` | `bool (ConnectorRegistry&)` | a lambda of `connectortools::deps` |
| 4,192 | 10,192 | 14,384 | `ChatBinding::afterResume` | `void (ResumeReport)` x2 | a lambda of `newBinding` |
| 6,608 | 7,632 | 14,240 | `TurnRun::storeResult` | `void (ResultCtx)` x3 | a lambda of `installProgress` |
| 14,144 | 0 | 14,144 | `function<unsigned long` | `u32 ()` | nothing found |
| 3,904 | 10,192 | 14,096 | `bootWith` | `void (ResumeReport)` x2 | a lambda of `newBinding` |

## The rest (under 14,000 B together)

| Together | Called by | The callback |
|---:|---|---|
| 13,888 | `readLoop` | `int (char*, size_t)` |
| 13,824 | `BatchBuilder::put` | `bool (Item, u64)` |
| 13,696 | `HistoryTools::searchNotes` | `bool (Principal, vector<notes::Note>&)` |
| 13,568 | `runExchange` | `bool (int, string)` |
| 13,472 | a lambda of `ChatBinding::deps` | `void (string, string, TokenUsage)` |
| 13,168 | `ToolRegistry::dispatch` | `string (string, string, string)` |
| 13,168 | `deliverHeld` | `Status (string, u64)` |
| 12,704 | `ChatBinding::setup` | `vector<string> ()` |
| 12,480 | `ToolRegistry::policyFor` | `ToolRegistry::Verdict (string)` |
| 12,432 | `TurnImages::~TurnImages` | `void (TurnImages&)` |
| 12,336 | `fireBindingFor` | `void (FireReport)` |
| 12,304 | `ProviderPark::loadLocked` | `int (string&)` |
| 12,176 | `lineSize` | `Status (string, size_t&, string&)` |
| 12,080 | `Exchange::wait` | `void (u32)` |
| 12,048 | `antDispatch` | `void (JsonDocument&)` |
| 12,048 | `gateMessage` | `string (string, string)` |
| 11,904 | `imageparts::antUploadImages` | `string ()` |
| 11,872 | `TxArena::init` | `void* (size_t)` |
| 11,856 | `ProviderPark::flush` | `bool (string)` |
| 11,840 | `TxArena::~TxArena` | `void (void*)` |
| 11,840 | `TxArena::init` | `void (void*)` |
| 11,344 | `viewedSizeOf` | `Status (string, size_t&, string&)` |
| 11,264 | `CompactDriver::swap` | `string ()` |
| 11,248 | `wire::prepareRouterResend` | `void (u32)` |
| 11,248 | a lambda of `ChatBinding::compactDeps` | `ChatSkills (Principal)` |
| 10,736 | `cheapestByEffectivePrice` | `u64 (string, string)` |
| 10,736 | `tryEmbed` | `void (EmbedFail, string)` |
| 10,704 | `discovery::update` | `void (ConnectorRegistry&)` |
| 10,672 | `JobEngine::pump` | `string (string, string, string, string, string, string, string)` |
| 10,464 | `function<void` | `void (string)` |
| 10,400 | `function<string` | `string ()` |
| 10,336 | `TurnRun::epoch` | `u64 ()` |
| 10,192 | `fallbackSlots` | `string (string)` |
| 10,128 | `CompactDriver::loadCtl` | `string ()` |
| 10,064 | `ChatBinding::skillFacts` | `ChatSkills (Principal)` |
| 10,048 | `Run::eachRow` | `void (DayRow)` |
| 10,032 | `JobEngine::dispatchSpawn` | `string (string, string, string)` |
| 9,936 | `prefs::withStore` | `void (OwnerPrefs&)` |
| 9,920 | `ChatWire::render` | `string ()` |
| 9,824 | `AnthropicWire::render` | `string ()` |
| 9,808 | `ChatBinding::setup` | `string (Principal)` |
| 9,776 | `urlfetch::httpsGetStream` | `bool (unsigned char const*, size_t)` |
| 9,616 | `provider_verify::runOne` | `provider_verify::SyncOutcome ()` |
| 9,600 | `loops::withTable` | `void (vector<LoopRecord>&)` |
| 9,488 | `coordinates` | `string ()` |
| 9,472 | `JobEngine::restoreUnreported` | `string (string, string, string)` |
| 9,424 | `JobEngine::spillWholeReply` | `string (string, string, string, string, string)` |
| 9,216 | `BootResume::now` | `u64 ()` |
| 9,152 | `runRoutine` | `void (PlainHooks&)` |
| 9,152 | `JobEngine::pump` | `string (string, string, string, string, string)` |
| 9,040 | `customVerify` | `int (HttpRequest, string&)` |
| 9,024 | `HistoryTools::oldFor` | `OldRows* (string)` |
| 8,800 | `ToolRegistry::unknownToolText` | `int ()` |
| 8,496 | `e2cmd::handle` | `String (String)` |
| 8,464 | `UsageLedger::pruneTags` | `bool (string)` |
| 8,304 | `HistoryTools::filesFound` | `bool (Principal, string, string, FileSearch&)` |
| 8,304 | `HistoryTools::filesFound` | `bool (Principal, string, FileSearch&)` |
| 8,192 | `ConnectorTools::log` | `void (string)` |
| 8,192 | `ConnectorTools::log` | `void (vector<pair<string, string >, allocator<pair<string, string > > >)` |
| 8,000 | `HistoryTools::searchMemories` | `bool (Principal, string, string&)` |
| 7,952 | `HistoryTools::viewPhoto` | `bool (string)` |
| 7,360 | `sendPart` | `bool (string, string)` |
| 7,312 | `deliverTurn` | `bool (string, string)` |
| 7,264 | `function<bool` | `bool (string, string)` |
| 7,200 | `ToolRegistry::unknownToolText` | `string (string)` |
| 6,928 | `ToolRegistry::dispatch` | `ToolResult (JsonObjectConst, Principal)` |
| 6,752 | `TurnRun::commitPhotos` | `void (vector<string>)` |
| 6,736 | `TurnRun::open` | `string ()` |
| 6,704 | `ChatBinding::deps` | `function<bool (vector<RecentFile>&)> (Principal)` |
| 6,688 | `TurnRun::askNow` | `LimitChat (string)` |
| 6,480 | `checkDigest0` | `bool (string)` |
| 6,192 | `HeldStore::save` | `bool (string)` |
| 6,128 | `TurnRun::askNow` | `string (string)` |
| 6,128 | `TurnRun::askNow` | `string ()` |
| 6,128 | `deliverHeld` | `OwnerSink::Recheck (string, string&)` |
| 5,888 | `ChatBinding::migrateOld` | `bool (MigrateDeps&)` |
| 5,808 | `migrate` | `bool (string, string)` |
| 5,808 | `limitChatOr` | `LimitChat (string)` |
| 5,456 | `ChatBinding::refreshWho` | `Principal (string)` |
| 5,232 | `writeThrough` | `void (string)` |
| 5,232 | `default_delete<TxArena>::operator` | `void (void*)` |
| 5,200 | `mergeNotes` | `void (string)` |
| 5,168 | `plaindevice::switchHeadWith` | `bool (string, string)` |
| 5,168 | `SeenIndex::init` | `void* (size_t)` |
| 4,992 | `ProgressReporter::close` | `bool (string, long long, string)` |
| 4,896 | `ChatBinding::turnDone` | `string (OwnerLine)` |
| 4,464 | `JobEngine::chatIsOwner` | `Principal (string)` |
| 4,432 | `pickOpenProvider` | `string (string)` |
| 4,416 | `function<string` | `string (string)` |
| 4,176 | `ChatBinding::setup` | `ConnectorFacts ()` |
| 3,920 | a lambda of `installResume` | `HeadState* ()` |
| 3,808 | `JobEngine::addFreshResult` | `string (char const*, char const*, string, string)` |
| 3,792 | `JobEngine::dispatchSpawn` | `void (SpawnEv)` |
| 3,632 | `ChatBinding::setup` | `void (TurnCtx, TurnSetup&)` |
| 3,472 | `HeldStore::load` | `string ()` |
| 3,104 | `e2cmd::handle` | `bool (String, String&)` |
| 3,104 | `e2cmd::handle` | `bool (String)` |
| 3,088 | `standInGate` | `bool (ErrorClass)` |
| 2,832 | `loops::createLoop` | `string ()` |
| 2,800 | `TurnImages::fallbackOf` | `string (TurnImage&)` |
| 2,784 | `recheckParked` | `RecheckAnswer (string)` |
| 2,752 | `embedForStore` | `vector<signed char> (string, string&)` |
| 2,640 | `JobEngine::pump` | `void (ResultEv)` |
| 2,528 | `deleteAt` | `u32 ()` |
| 2,448 | `drainOne` | `bool (string, Principal&)` |
| 2,240 | `recheckParked` | `string (string)` |
| 2,128 | `loops::deliveryFor` | `bool (string)` |
| 2,064 | `tgarc::Archive::transfer` | `bool ()` |
| 2,048 | `tryEmbed` | `string ()` |
| 1,584 | `tgarchive::tick` | `bool ()` |
| 1,392 | `net::ownerTextIntake` | `bool (string, string)` |
