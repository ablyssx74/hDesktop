// Haiku's private MessengerPrivate.h, without the token space it includes (not installed here): BMessenger::Private, which
// can make a messenger to a window's own port and handler token.
#ifndef MESSENGER_PRIVATE_H
#define MESSENGER_PRIVATE_H

#include <Messenger.h>

class BMessenger::Private {
	public:
		Private(BMessenger* messenger) : fMessenger(messenger) {}
		Private(BMessenger& messenger) : fMessenger(&messenger) {}

		void SetTo(team_id team, port_id port, int32 token)
			{ fMessenger->_SetTo(team, port, token); }

	private:
		BMessenger* fMessenger;
};

#endif	// MESSENGER_PRIVATE_H
