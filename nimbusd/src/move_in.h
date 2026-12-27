#pragma once
#include <string>

// move_in - an instance's data from a daemon before v6, made readable for this one before the conversation rows are
// loaded (design v6.5.0 B11; lane E2-MOV1 writes the body). Called once, by Rig::buildMemory, before the episodic store
// reads its day files. Nothing in it may stop the start: what cannot be read stays as it is.
namespace nimbusd {

inline void moveInBeforeHydrate(const std::string& dataDir) { (void)dataDir; }

}  // namespace nimbusd
