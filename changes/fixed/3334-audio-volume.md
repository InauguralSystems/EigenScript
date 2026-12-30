- `audio_volume` preserves fractional gains between 0 and 4 again. A gain of
  0.5 halves the sample amplitude, and gains below 0.5 no longer mute the
  channel by rounding to zero (#3334).
