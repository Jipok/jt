/* Screen/history rows and a bounded destination for one resize. Include after st.h. */
typedef struct { Line cells; int width, capacity, used; } HistoryRow;
typedef struct { int x, y, after, nx, ny, pending; } FlowMark;
typedef struct {
	HistoryRow *rows;
	Line partial;
	int col, cap, total, x, stop;
} Flow;

Glyph emptycell(void);
int rowused(Line, int);
void flowrow(Flow *, HistoryRow, int, FlowMark *, int, int);
