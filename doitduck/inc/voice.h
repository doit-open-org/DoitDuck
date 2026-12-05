#ifndef DOITDUCK_VOICE_H
#define DOITDUCK_VOICE_H

#define VOICE_MAX_WAKE 4
#define VOICE_MAX_COMMANDS 48

enum voice_event { VOICE_WAKE, VOICE_COMMAND, VOICE_TIMEOUT };

int voice_listening(void); /* Records audio activity and returns whether recognition is enabled. */
void voice_engine(int available, int waits_for_command);
void voice_result(enum voice_event event, const char *words, float score);

#endif
