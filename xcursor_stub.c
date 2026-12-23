/* Pugl links libXcursor. These plugs only need the symbols to resolve.
 * A missing theme falls back to the core cursor, which is enough to draw.
 */
typedef unsigned long Cursor;
typedef struct XcursorImage XcursorImage;

int
XcursorGetDefaultSize(void* display)
{
	(void)display;
	return 24;
}

const char*
XcursorGetTheme(void* display)
{
	(void)display;
	return 0;
}

void
XcursorImageDestroy(XcursorImage* image)
{
	(void)image;
}

Cursor
XcursorImageLoadCursor(void* display, const XcursorImage* image)
{
	(void)display;
	(void)image;
	return 0;
}

XcursorImage*
XcursorLibraryLoadImage(const char* name, const char* theme, int size)
{
	(void)name;
	(void)theme;
	(void)size;
	return 0;
}
