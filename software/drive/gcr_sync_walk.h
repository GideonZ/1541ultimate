/*
 * gcr_sync_walk.h -- when a search from sync mark to sync mark has seen a
 * whole track.
 *
 * convert_gcr_track_to_bin() goes from one sync mark to the next until it has
 * the sectors of the track. A track need not hold them, so the search needs
 * an end of its own: twice round the track, after which every block has been
 * seen behind its header.
 *
 * The way is measured from one sync mark found to the next. The position the
 * search starts from is no measure: a block that runs over the end of the
 * track puts it back to the beginning, in front of the mark it came from.
 *
 * A free function over plain integers, like gcr_track_bounds.h and for the
 * same reason: it can be tested on a build host. See software/drive/tests/.
 */
#ifndef DRIVE_GCR_SYNC_WALK_H
#define DRIVE_GCR_SYNC_WALK_H

/* Adds the way from the sync mark at offset `from` to the one at offset `to`
 * to `searched`, and returns whether the search may go on. Both offsets count
 * from the beginning of the track. The same mark again is once round, which
 * is all a track with one sync mark gives. */
static inline bool gcr_sync_walk_goes_on(int &searched, int from, int to, int track_len)
{
    int step = to - from;
    if (step <= 0) {
        step += track_len;
    }
    searched += step;
    return searched <= 2 * track_len;
}

#endif
