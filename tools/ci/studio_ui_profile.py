"""Shared targeted Studio UI checks for Release and the diagnostic design EXE."""
import sys

TESTS = ('juce_note_grid', 'juce_drum_grid', 'midi_live', 'midi_recording',
         'midi_clips', 'juce_track_header_layout', 'juce_svg_runtime',
         'juce_track_folders', 'juce_track_rename', 'groove_riff')
TARGETS = ('MoonRiverStudioJuce', 'mrs_midi_live_tests', 'mrs_midi_record_tests', 'mrs_midi_clip_tests', 'mrs_groove_riff_tests')

if __name__ == '__main__':
    if sys.argv[1:] not in (['tests'], ['targets']):
        raise SystemExit('Expected tests or targets')
    print('\n'.join(TESTS if sys.argv[1] == 'tests' else TARGETS))
