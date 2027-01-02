`capnp_list_get_struct` and `capnp_list_getp` return the right element when `out` is the list handle itself, and `capnp_struct_list_view_open` opens a view from the view's own `list` member.
A composite element read that way used to have 0 data words, and `capnp_list_getp` also dropped its pointer section.
The view open used to clear the handle first and return `CAPNP_ERR_KIND`.
