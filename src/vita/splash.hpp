#pragma once

namespace vita_splash {
// Shows the embedded boot splash directly on the display. False if it could not.
bool ShowSplash();
// Holds the splash until minimumMicros after ShowSplash, then blanks and frees
// it. Call before the renderer initialises; a no-op when nothing is shown.
void FinishSplash(unsigned minimumMicros);
// The author's credit notice (NOTICE.txt), also written to the log.
const char* Notice();
}
