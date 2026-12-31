- Repeated searches in `regex_find` and `regex_replace` keep the original
  start of the text. A leading `^` can match only there. On hosts with
  `REG_STARTEND`, each search also reuses the text length (#3282, #3300).
