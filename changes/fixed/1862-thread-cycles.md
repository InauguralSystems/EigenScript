- Collect list and dictionary cycles dropped by workers or the main thread
  during multithreaded execution at the next single-threaded collection
  or exit sweep. A native frame active at spawn can still miss a drop. (#1862)
