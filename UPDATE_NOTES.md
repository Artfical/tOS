# The mouse pointer on VMware

## desktop | Fixed
- On VMware the mouse pointer could stay where it was while the mouse moved. tOS left the pointer to VMware's display there; it draws it itself again.
- A USB mouse whose reports were taken for errors did not move the pointer.
- When the signal of the mouse gets lost, tOS now looks for what the mouse sent by itself, so the mouse and the keyboard do not stop.
