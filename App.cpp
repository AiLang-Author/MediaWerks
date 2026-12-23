#include <Alert.h>
#include <Application.h>
#include <OS.h>

#include "Commands.h"
#include "Engine.h"
#include "MainWindow.h"

// The fatal thread may hold the engine lock. Go() on that thread would
// redraw the session window and take the lock again. A side thread shows
// the alert, and the fatal thread waits without running the window loop.
static int32
crash_alert(void* data)
{
	sem_id done = *(sem_id*)data;
	BAlert* alert = new BAlert("MediaWerks", "The app crashed.", "Exit",
		NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
	alert->Go();
	release_sem(done);
	return 0;
}

static void
crash_and_exit(const char* text)
{
	(void)text;
	if (be_app == NULL)
		return;
	sem_id done = create_sem(0, "mediawerks-crash");
	if (done < 0)
		return;
	thread_id thread = spawn_thread(crash_alert, "crash-alert",
		B_NORMAL_PRIORITY, &done);
	if (thread < 0 || resume_thread(thread) != B_OK)
		return;
	while (acquire_sem(done) == B_INTERRUPTED) {
	}
}

// MediaWerks. Named for MetroWerks CodeWarrior. The arrange and console
// are this program. The engine underneath is Ardour, through libardour.

class MediaWerksApp : public BApplication {
public:
	MediaWerksApp()
		:
		BApplication("application/x-vnd.kanso-mediawerks")
	{
	}

	void ReadyToRun()
	{
		// ScanPlugins runs in the window constructor. VST3 instantiate
		// needs AudioEngine::instance(), so the engine starts first.
		// Working copy of home/test. The original stays untouched.
		engine_start("/data/sandboxes/ardour/home/live", "test");
		MainWindow* window = new MainWindow();
		window->Show();
		window->PostMessage(kMsgEngine);
	}

	bool QuitRequested()
	{
		engine_shutdown();
		return true;
	}
};

int
main()
{
	engine_prepare();
	engine_set_crash_handler(crash_and_exit);
	MediaWerksApp app;
	app.Run();
	engine_shutdown();
	return 0;
}
