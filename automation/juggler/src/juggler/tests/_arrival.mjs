// Page.dispatchMouseEvent ties the release of a click to its press in the turn each command ARRIVES (_pressOnArrival),
// before any await. A test that calls _dispatchMouseEvent itself, one command after the other (or all of them in the
// turn they are made, as the client sends a stroke), gives it the record of the press the same way: the call is the
// arrival.
export function withArrival(object) {
  const dispatch = object._dispatchMouseEvent;
  object._dispatchMouseEvent = (options, armed, ticket) =>
    dispatch.call(object, options, armed, ticket, object._pressOnArrival(options.type));
  return object;
}
