# Open questions

Delete a question once a note answers it.

## Technical

What is good struct hygiene? What order of primitives do we need?

What do we need to do end to end, to define an SBE layout, and accept information?

How do we outline offsets for binary formats? Why are structs fine? How do I know what slows down performance? i.e I dont know if a struct with the variables is slower or faster
than just having a bunch of variables individually.

What does "on the wire" mean?

Why does the size/order of the content we recieve not actually matter? Does it matter for our buffer?

Move semantics: copy vs move (`const T&` vs `T&&`), `= delete` vs `= default`, what a defaulted move leaves behind in the moved-from object, and why `std::vector<OrderMap>` won't compile without a move constructor even though we `reserve()` and it never reallocates.

Order map: on a replayed real feed day, what's the peak live-order count per stock (→ order_capacity), the day's max ref, and does a direct array orders[ref] beat our per-stock maps on p99?

## Finance

What is a market data book? How is it stored/updated locally?

How do markets send data to firms as fast as possible? What is all the types of data that firms even send out to markets? Just orders/cancels?
