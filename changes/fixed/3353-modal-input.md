- Tab and Return in the app loop stay inside the top dialog. Clicking a
  dialog button now removes the dialog from the modal stack before its
  callback runs. Callbacks that also call `pop_modal` should remove that
  call to keep the underlying dialog open (#3353, #3354).
