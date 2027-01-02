- A default that reads its own parameter now consistently sees `null`.
  Repeating a call with no arguments could give an empty list instead (#3314).
