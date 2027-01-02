// Regression tests for GideonZ/1541ultimate#1217: the search of
// convert_gcr_track_to_bin() for the next sync mark did not end on a track
// that holds one sync mark and no sector, and the drive stayed locked.
//
// What is tested here is the rule that ends the search, gcr_sync_walk.h, with
// the positions find_sync() gives on such tracks. The loop around it needs the
// GCR decoder of the FPGA and is run on a device by the suite
// d64-single-sync-track.

#include "../../io/usb/tests/host_test/host_test.h"
#include "../gcr_sync_walk.h"

namespace {

const int kTrack1Len  = 7692;  // tracks 1 to 17
const int kTrack18Len = 7142;  // tracks 18 to 24

// Goes from mark to mark in the order given, over and over, as the loop does
// on a track it cannot take a sector from, and counts the marks it is allowed
// to look at. Gives up at `limit`, which no test may reach.
int marks_looked_at(const int *marks, int count, int track_len, int limit = 1000)
{
    int searched = 0;
    int from = 0;  // the search starts at the beginning of the track
    int looked = 0;
    while (looked < limit) {
        int to = marks[looked % count];
        if (!gcr_sync_walk_goes_on(searched, from, to, track_len)) {
            break;
        }
        from = to;
        looked++;
    }
    return looked;
}

} // namespace

// ------------------------------------------------------------ one mark --

TEST(OneSyncMark, EndsWhereverTheMarkLies)
{
    // The track rpm3.prg writes: all $FF, then five $5A. find_sync() returns
    // the same position every time. Before the fix this never ended.
    for (int mark = 0; mark < kTrack1Len; mark++) {
        EXPECT_EQ(marks_looked_at(&mark, 1, kTrack1Len), 2);
    }
}

TEST(OneSyncMark, EndsWithAHeaderAcrossTheEndOfTheTrack)
{
    // The case a comparison with the position searched from cannot tell: the
    // header behind the mark runs over the end of the track, so the search
    // goes on from the beginning, in front of the mark. Found again, the mark
    // lies ahead of that position every time and looks like progress.
    const int mark = kTrack18Len - 10;
    const int searched_from = 5;  // ten header bytes behind the mark, wrapped
    EXPECT_TRUE(mark > searched_from);
    EXPECT_EQ(marks_looked_at(&mark, 1, kTrack18Len), 2);
}

TEST(OneSyncMark, EndsOnTheShortestTrack)
{
    // UCI's decode_track passes whatever length it is given.
    const int mark = 0;
    EXPECT_EQ(marks_looked_at(&mark, 1, 1), 2);
}

// ---------------------------------------------------------- whole track --

TEST(WholeTrack, IsSeenTwice)
{
    // 21 sectors, a mark in front of each header and each data block. Twice
    // round, so that the block the search began in the middle of is seen
    // behind its header as well.
    int marks[42];
    for (int i = 0; i < 42; i++) {
        marks[i] = 7 + i * (kTrack1Len / 42);
    }
    EXPECT_EQ(marks_looked_at(marks, 42, kTrack1Len), 84);
}

TEST(WholeTrack, IsSeenOnceAndOneMarkMoreWithAMarkAtTheBeginning)
{
    // A mark at offset 0 is a whole round away from where the search starts,
    // so one round is spent before the first block. What is left takes the
    // search once round and back to that mark, which is the one block that
    // could have been met without its header.
    int marks[42];
    for (int i = 0; i < 42; i++) {
        marks[i] = i * (kTrack1Len / 42);
    }
    EXPECT_EQ(marks_looked_at(marks, 42, kTrack1Len), 43);
}

// -------------------------------------------------------------- the rule --

TEST(Rule, CountsTheSameMarkAsOnceRound)
{
    int searched = 0;
    EXPECT_TRUE(gcr_sync_walk_goes_on(searched, 100, 100, kTrack1Len));
    EXPECT_EQ(searched, kTrack1Len);
}

TEST(Rule, CountsAnEarlierMarkAsTheWayRoundTheEnd)
{
    int searched = 0;
    EXPECT_TRUE(gcr_sync_walk_goes_on(searched, kTrack1Len - 10, 20, kTrack1Len));
    EXPECT_EQ(searched, 30);
}

TEST(Rule, AllowsExactlyTwiceRoundAndNoMore)
{
    int searched = 2 * kTrack1Len - 50;
    EXPECT_TRUE(gcr_sync_walk_goes_on(searched, 0, 50, kTrack1Len));
    EXPECT_EQ(searched, 2 * kTrack1Len);
    EXPECT_FALSE(gcr_sync_walk_goes_on(searched, 50, 51, kTrack1Len));
}
